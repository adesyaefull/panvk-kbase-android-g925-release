/*
 * Copyright © 2021 Collabora Ltd.
 * Copyright © 2025 Arm Ltd.
 *
 * Derived from tu_wsi.c:
 * Copyright © 2016 Red Hat
 * Copyright © 2015 Intel Corporation
 *
 * SPDX-License-Identifier: MIT
 */

#include "panvk_wsi.h"
#include "panvk_instance.h"
#include "panvk_physical_device.h"

#include "vk_alloc.h"
#include "vk_util.h"
#include "wsi_common.h"
#include "wsi_common_entrypoints.h"

#ifdef VK_USE_PLATFORM_ANDROID_KHR
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <unistd.h>

#include "panvk_device.h"
#include "panvk_entrypoints.h"
#include "android/native_window.h"
#include "system/graphics-base-v1.0.h"
#include "system/window.h"
#include "util/simple_mtx.h"
#include "vulkan/vk_android_native_buffer.h"
#include "wsi_common_private.h"

#define PANVK_ANDROID_MAX_SWAPCHAIN_IMAGES 4
#define PANVK_ANDROID_MAX_SWAPCHAIN_BUFFERS 8

int ANativeWindow_setUsage(ANativeWindow *window, uint64_t usage);
int ANativeWindow_setBufferCount(ANativeWindow *window, size_t buffer_count);

struct panvk_android_surface {
   VkIcdSurfaceAndroid icd;
   simple_mtx_t lock;
   uint32_t swapchain_count;
   bool connected;
   bool transform_set;
};

struct panvk_android_image {
   struct wsi_image base;
   struct ANativeWindowBuffer *buffer;
   int acquire_fence_fd;
   bool dequeued;
   bool acquired;
};

struct panvk_android_swapchain {
   struct wsi_swapchain base;
   struct panvk_android_surface *surface;
   ANativeWindow *window;
   simple_mtx_t lock;
   uint64_t gralloc_usage;
   VkNativeBufferUsage2ANDROID gralloc_usage2;
   uint32_t image_count;
   struct panvk_android_image images[0];
};
VK_DEFINE_NONDISP_HANDLE_CASTS(panvk_android_swapchain, base.base,
                               VkSwapchainKHR, VK_OBJECT_TYPE_SWAPCHAIN_KHR)

struct panvk_android_wsi {
   struct wsi_interface base;
};

static bool
panvk_android_is_g925(struct wsi_device *wsi)
{
   VK_FROM_HANDLE(panvk_physical_device, pdev, wsi->pdevice);
   const uint32_t gpu_id = pdev->kmod.dev->props.gpu_id;
   return gpu_id == 0xd8300015 || gpu_id == 0xd8300010;
}

static VkSurfaceTransformFlagBitsKHR
panvk_android_transform_from_hint(int transform)
{
   switch (transform) {
   case 0:
      return VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
   case HAL_TRANSFORM_ROT_90:
      return VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR;
   case HAL_TRANSFORM_ROT_180:
      return VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR;
   case HAL_TRANSFORM_ROT_270:
      return VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR;
   default:
      return 0;
   }
}

static bool
panvk_android_inverse_transform_to_native(
   VkSurfaceTransformFlagBitsKHR transform, int *native_transform)
{
   switch (transform) {
   case VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR:
      *native_transform = 0;
      return true;
   case VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR:
      *native_transform = HAL_TRANSFORM_ROT_270;
      return true;
   case VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR:
      *native_transform = HAL_TRANSFORM_ROT_180;
      return true;
   case VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR:
      *native_transform = HAL_TRANSFORM_ROT_90;
      return true;
   default:
      return false;
   }
}

static VkResult
panvk_android_get_extent(ANativeWindow *window, VkExtent2D *extent)
{
   int width, height;
   if (window->query(window, NATIVE_WINDOW_WIDTH, &width) != 0 ||
       window->query(window, NATIVE_WINDOW_HEIGHT, &height) != 0 ||
       width < 0 || height < 0)
      return VK_ERROR_SURFACE_LOST_KHR;

   *extent = (VkExtent2D) {width, height};
   return VK_SUCCESS;
}

static bool
panvk_android_format_supported(struct wsi_device *wsi, VkFormat format,
                              VkImageUsageFlags usage)
{
   const VkPhysicalDeviceImageFormatInfo2 info = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
      .format = format,
      .type = VK_IMAGE_TYPE_2D,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = usage,
   };
   VkImageFormatProperties2 props = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2,
   };

   return wsi->GetPhysicalDeviceImageFormatProperties2(wsi->pdevice, &info,
                                                        &props) == VK_SUCCESS;
}

static VkResult
panvk_android_surface_get_support(VkIcdSurfaceBase *surface,
                                  struct wsi_device *wsi,
                                  uint32_t queue_family,
                                  VkBool32 *supported)
{
   *supported = queue_family < wsi->queue_family_count;
   return VK_SUCCESS;
}

static VkResult
panvk_android_surface_get_capabilities(VkIcdSurfaceBase *surface,
                                       struct wsi_device *wsi,
                                       VkSurfaceCapabilities2KHR *caps)
{
   struct panvk_android_surface *android_surface =
      (struct panvk_android_surface *)surface;
   VkExtent2D extent;
   int min_undequeued = 0;
   if (panvk_android_get_extent(android_surface->icd.window, &extent) != VK_SUCCESS ||
       android_surface->icd.window->query(
          android_surface->icd.window, NATIVE_WINDOW_MIN_UNDEQUEUED_BUFFERS,
          &min_undequeued) != 0 ||
       min_undequeued < 0 ||
       (panvk_android_is_g925(wsi) &&
        min_undequeued >= PANVK_ANDROID_MAX_SWAPCHAIN_BUFFERS))
      return VK_ERROR_SURFACE_LOST_KHR;

   const bool is_g925 = panvk_android_is_g925(wsi);
   VkSurfaceCapabilitiesKHR *surface_caps = &caps->surfaceCapabilities;
   surface_caps->minImageCount =
      is_g925 ? 2 : MAX2(2, min_undequeued + 1);
   surface_caps->maxImageCount =
      is_g925 ? PANVK_ANDROID_MAX_SWAPCHAIN_IMAGES : 0;
   surface_caps->currentExtent = extent;
   surface_caps->minImageExtent = (VkExtent2D) {1, 1};
   surface_caps->maxImageExtent =
      is_g925 ? (VkExtent2D) {4096, 4096}
              : (VkExtent2D) {wsi->maxImageDimension2D,
                              wsi->maxImageDimension2D};
   surface_caps->maxImageArrayLayers = 1;
   surface_caps->supportedTransforms = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
   surface_caps->currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
   if (is_g925) {
      surface_caps->supportedTransforms |=
         VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR |
         VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR |
         VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR;

      int native_transform = 0;
      if (android_surface->icd.window->query(
             android_surface->icd.window, NATIVE_WINDOW_TRANSFORM_HINT,
             &native_transform) == 0) {
         VkSurfaceTransformFlagBitsKHR hint =
            panvk_android_transform_from_hint(native_transform);
         if (hint)
            surface_caps->currentTransform = hint;
         else
            mesa_logi("panvk: ignoring unsupported Android transform hint 0x%x",
                      native_transform);
      } else {
         mesa_logi("panvk: Android transform hint query failed; using identity");
      }
   }
   surface_caps->supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
   surface_caps->supportedUsageFlags =
      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
      VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
      VK_IMAGE_USAGE_TRANSFER_DST_BIT |
      VK_IMAGE_USAGE_SAMPLED_BIT;

   VkImageUsageFlags2CreateInfoKHR *usage2 =
      vk_find_struct(caps->pNext, IMAGE_USAGE_FLAGS_2_CREATE_INFO_KHR);
   if (usage2)
      usage2->usage = surface_caps->supportedUsageFlags;

   return VK_SUCCESS;
}

static VkResult
panvk_android_surface_get_capabilities2(VkIcdSurfaceBase *surface,
                                       struct wsi_device *wsi,
                                       const void *info_next,
                                       VkSurfaceCapabilities2KHR *caps)
{
   VkResult result =
      panvk_android_surface_get_capabilities(surface, wsi, caps);
   if (result != VK_SUCCESS)
      return result;

   vk_foreach_struct(sType, ext, caps->pNext) {
      switch (sType) {
      case VK_STRUCTURE_TYPE_SURFACE_PROTECTED_CAPABILITIES_KHR:
         ((VkSurfaceProtectedCapabilitiesKHR *)ext)->supportsProtected = VK_FALSE;
         break;
      case VK_STRUCTURE_TYPE_SURFACE_PRESENT_SCALING_CAPABILITIES_KHR: {
         VkSurfacePresentScalingCapabilitiesKHR *scaling = ext;
         scaling->supportedPresentScaling = 0;
         scaling->supportedPresentGravityX = 0;
         scaling->supportedPresentGravityY = 0;
         scaling->minScaledImageExtent = caps->surfaceCapabilities.minImageExtent;
         scaling->maxScaledImageExtent = caps->surfaceCapabilities.maxImageExtent;
         break;
      }
      case VK_STRUCTURE_TYPE_SURFACE_PRESENT_MODE_COMPATIBILITY_KHR: {
         VkSurfacePresentModeCompatibilityKHR *compatibility = ext;
         if (!compatibility->pPresentModes) {
            compatibility->presentModeCount = 1;
         } else {
            uint32_t count = MIN2(compatibility->presentModeCount, 1);
            if (count)
               compatibility->pPresentModes[0] = VK_PRESENT_MODE_FIFO_KHR;
            compatibility->presentModeCount = count;
         }
         break;
      }
      default:
         break;
      }
   }

   return VK_SUCCESS;
}

static const VkFormat panvk_android_surface_formats[] = {
   VK_FORMAT_R8G8B8A8_UNORM,
   VK_FORMAT_B8G8R8A8_UNORM,
};

static VkResult
panvk_android_surface_get_formats(VkIcdSurfaceBase *surface,
                                  struct wsi_device *wsi,
                                  uint32_t *count,
                                  VkSurfaceFormatKHR *formats)
{
   VK_OUTARRAY_MAKE_TYPED(VkSurfaceFormatKHR, out, formats, count);
   for (uint32_t i = 0; i < ARRAY_SIZE(panvk_android_surface_formats); i++) {
      VkFormat format = panvk_android_surface_formats[i];
      if (!panvk_android_format_supported(wsi, format,
                                          VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))
         continue;

      vk_outarray_append_typed(VkSurfaceFormatKHR, &out, surface_format) {
         surface_format->format = format;
         surface_format->colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
      }
   }

   return vk_outarray_status(&out);
}

static VkResult
panvk_android_surface_get_formats2(VkIcdSurfaceBase *surface,
                                   struct wsi_device *wsi,
                                   const void *info_next,
                                   uint32_t *count,
                                   VkSurfaceFormat2KHR *formats)
{
   VK_OUTARRAY_MAKE_TYPED(VkSurfaceFormat2KHR, out, formats, count);
   for (uint32_t i = 0; i < ARRAY_SIZE(panvk_android_surface_formats); i++) {
      VkFormat format = panvk_android_surface_formats[i];
      if (!panvk_android_format_supported(wsi, format,
                                          VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))
         continue;

      vk_outarray_append_typed(VkSurfaceFormat2KHR, &out, surface_format) {
         surface_format->surfaceFormat.format = format;
         surface_format->surfaceFormat.colorSpace =
            VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
      }
   }

   return vk_outarray_status(&out);
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_GetPhysicalDeviceSurfaceFormats2KHR(
   VkPhysicalDevice physicalDevice,
   const VkPhysicalDeviceSurfaceInfo2KHR *surfaceInfo,
   uint32_t *surfaceFormatCount,
   VkSurfaceFormat2KHR *surfaceFormats)
{
   VkResult result = wsi_GetPhysicalDeviceSurfaceFormats2KHR(
      physicalDevice, surfaceInfo, surfaceFormatCount, surfaceFormats);
   if ((result != VK_SUCCESS && result != VK_INCOMPLETE) || !surfaceFormats)
      return result;

   VK_FROM_HANDLE(panvk_physical_device, pdev, physicalDevice);
   ICD_FROM_HANDLE(VkIcdSurfaceBase, surface, surfaceInfo->surface);
   if (surface->platform != VK_ICD_WSI_PLATFORM_ANDROID ||
       !pdev->vk.supported_extensions.EXT_image_compression_control_swapchain)
      return result;

   for (uint32_t i = 0; i < *surfaceFormatCount; i++) {
      VkImageCompressionPropertiesEXT *compression_props =
         vk_find_struct(surfaceFormats[i].pNext,
                        IMAGE_COMPRESSION_PROPERTIES_EXT);
      if (!compression_props)
         continue;

      const VkImageCompressionControlEXT compression_control = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_COMPRESSION_CONTROL_EXT,
         .flags = VK_IMAGE_COMPRESSION_DISABLED_EXT,
      };
      const VkPhysicalDeviceImageFormatInfo2 image_format_info = {
         .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
         .pNext = &compression_control,
         .format = surfaceFormats[i].surfaceFormat.format,
         .type = VK_IMAGE_TYPE_2D,
         .tiling = VK_IMAGE_TILING_OPTIMAL,
         .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
      };
      VkImageCompressionPropertiesEXT supported_compression = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_COMPRESSION_PROPERTIES_EXT,
      };
      VkImageFormatProperties2 image_format_props = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2,
         .pNext = &supported_compression,
      };

      VkResult format_result =
         pdev->wsi_device.GetPhysicalDeviceImageFormatProperties2(
            pdev->wsi_device.pdevice, &image_format_info,
            &image_format_props);
      if (format_result == VK_SUCCESS) {
         compression_props->imageCompressionFlags =
            supported_compression.imageCompressionFlags;
         compression_props->imageCompressionFixedRateFlags =
            supported_compression.imageCompressionFixedRateFlags;
      } else if (format_result != VK_ERROR_FORMAT_NOT_SUPPORTED) {
         return format_result;
      }
   }

   return result;
}

static VkResult
panvk_android_surface_get_present_modes(VkIcdSurfaceBase *surface,
                                        struct wsi_device *wsi,
                                        uint32_t *count,
                                        VkPresentModeKHR *modes)
{
   if (!modes) {
      *count = 1;
      return VK_SUCCESS;
   }

   if (*count == 0)
      return VK_INCOMPLETE;

   modes[0] = VK_PRESENT_MODE_FIFO_KHR;
   *count = 1;
   return VK_SUCCESS;
}

static VkResult
panvk_android_surface_get_present_rectangles(VkIcdSurfaceBase *surface,
                                             struct wsi_device *wsi,
                                             uint32_t *count,
                                             VkRect2D *rects)
{
   struct panvk_android_surface *android_surface =
      (struct panvk_android_surface *)surface;
   VkExtent2D extent;
   VkResult result =
      panvk_android_get_extent(android_surface->icd.window, &extent);
   if (result != VK_SUCCESS)
      return result;

   VK_OUTARRAY_MAKE_TYPED(VkRect2D, out, rects, count);
   vk_outarray_append_typed(VkRect2D, &out, rect) {
      *rect = (VkRect2D) {
         .offset = {0, 0},
         .extent = extent,
      };
   }

   return vk_outarray_status(&out);
}

static VkResult
panvk_android_surface_connect(struct panvk_android_surface *surface)
{
   simple_mtx_lock(&surface->lock);
   if (!surface->connected) {
      int ret = native_window_api_connect(surface->icd.window,
                                          NATIVE_WINDOW_API_EGL);
      if (ret != 0) {
         simple_mtx_unlock(&surface->lock);
         return VK_ERROR_NATIVE_WINDOW_IN_USE_KHR;
      }
      surface->connected = true;
   }
   surface->swapchain_count++;
   simple_mtx_unlock(&surface->lock);
   return VK_SUCCESS;
}

static void
panvk_android_surface_disconnect(struct panvk_android_surface *surface)
{
   simple_mtx_lock(&surface->lock);
   assert(surface->swapchain_count > 0);
   if (--surface->swapchain_count == 0 && surface->connected) {
      if (surface->transform_set) {
         int transform_ret =
            native_window_set_buffers_transform(surface->icd.window, 0);
         if (transform_ret != 0)
            mesa_loge("panvk: Android swapchain transform reset failed: %d",
                      transform_ret);
         surface->transform_set = false;
      }
      int ret = native_window_api_disconnect(surface->icd.window,
                                             NATIVE_WINDOW_API_EGL);
      if (ret != 0)
         mesa_loge("panvk: native window API disconnect failed: %d", ret);
      surface->connected = false;
   }
   simple_mtx_unlock(&surface->lock);
}

static struct wsi_image *
panvk_android_swapchain_get_image(struct wsi_swapchain *wsi_chain,
                                  uint32_t index)
{
   struct panvk_android_swapchain *chain =
      (struct panvk_android_swapchain *)wsi_chain;
   assert(index < chain->image_count);
   return &chain->images[index].base;
}

static VkResult
panvk_android_wait_fence(struct panvk_android_image *image, uint64_t timeout)
{
   if (image->acquire_fence_fd < 0)
      return VK_SUCCESS;

   uint64_t timeout_ms = timeout == UINT64_MAX ? UINT64_MAX :
      timeout / 1000000 + (timeout % 1000000 != 0);
   int poll_timeout = timeout_ms == UINT64_MAX ? -1 :
      (timeout_ms > INT_MAX ? INT_MAX : (int)timeout_ms);
   struct pollfd pfd = {
      .fd = image->acquire_fence_fd,
      .events = POLLIN,
   };

   int ret;
   do {
      ret = poll(&pfd, 1, poll_timeout);
   } while (ret < 0 && errno == EINTR);

   if (ret == 0)
      return timeout == 0 ? VK_NOT_READY : VK_TIMEOUT;
   if (ret < 0 || !(pfd.revents & POLLIN)) {
      close(image->acquire_fence_fd);
      image->acquire_fence_fd = -1;
      return VK_ERROR_SURFACE_LOST_KHR;
   }

   close(image->acquire_fence_fd);
   image->acquire_fence_fd = -1;
   return VK_SUCCESS;
}

static VkResult
panvk_android_swapchain_acquire(struct wsi_swapchain *wsi_chain,
                                const VkAcquireNextImageInfoKHR *info,
                                uint32_t *index)
{
   struct panvk_android_swapchain *chain =
      (struct panvk_android_swapchain *)wsi_chain;

   simple_mtx_lock(&chain->lock);
   struct panvk_android_image *image = NULL;
   for (uint32_t i = 0; i < chain->image_count; i++) {
      if (chain->images[i].dequeued && !chain->images[i].acquired) {
         image = &chain->images[i];
         *index = i;
         image->acquired = true;
         break;
      }
   }
   simple_mtx_unlock(&chain->lock);

   if (!image) {
      if (info->timeout == 0)
         return VK_NOT_READY;

      struct ANativeWindowBuffer *buffer = NULL;
      int fence_fd = -1;
      int ret = chain->window->dequeueBuffer(chain->window, &buffer, &fence_fd);
      if (ret != 0) {
         if (fence_fd >= 0)
            close(fence_fd);
         return VK_ERROR_SURFACE_LOST_KHR;
      }

      simple_mtx_lock(&chain->lock);
      for (uint32_t i = 0; i < chain->image_count; i++) {
         if (chain->images[i].buffer == buffer) {
            image = &chain->images[i];
            *index = i;
            image->dequeued = true;
            image->acquired = true;
            image->acquire_fence_fd = fence_fd;
            break;
         }
      }
      simple_mtx_unlock(&chain->lock);

      if (!image) {
         chain->window->cancelBuffer(chain->window, buffer, fence_fd);
         return VK_ERROR_OUT_OF_DATE_KHR;
      }
   }

   VkResult result = panvk_android_wait_fence(image, info->timeout);
   if (result != VK_SUCCESS) {
      simple_mtx_lock(&chain->lock);
      image->acquired = false;
      bool cancel = result != VK_TIMEOUT && result != VK_NOT_READY &&
                    image->dequeued;
      if (cancel)
         image->dequeued = false;
      simple_mtx_unlock(&chain->lock);

      if (cancel && chain->window->cancelBuffer(
                       chain->window, image->buffer, -1) != 0)
         mesa_loge("panvk: failed to cancel Android buffer after acquire error");
   }

   return result;
}

static VkResult
panvk_android_swapchain_release_images(struct wsi_swapchain *wsi_chain,
                                       uint32_t count,
                                       const uint32_t *indices)
{
   struct panvk_android_swapchain *chain =
      (struct panvk_android_swapchain *)wsi_chain;
   simple_mtx_lock(&chain->lock);
   for (uint32_t i = 0; i < count; i++) {
      assert(indices[i] < chain->image_count);
      chain->images[indices[i]].acquired = false;
   }
   simple_mtx_unlock(&chain->lock);
   return VK_SUCCESS;
}

static VkResult
panvk_android_swapchain_present(struct wsi_swapchain *wsi_chain,
                                uint32_t index,
                                uint64_t present_id,
                                const VkPresentRegionKHR *damage)
{
   struct panvk_android_swapchain *chain =
      (struct panvk_android_swapchain *)wsi_chain;
   struct panvk_android_image *image = &chain->images[index];

   simple_mtx_lock(&chain->lock);
   if (!image->dequeued || !image->acquired) {
      simple_mtx_unlock(&chain->lock);
      return VK_ERROR_OUT_OF_DATE_KHR;
   }

   int ret = chain->window->queueBuffer(chain->window, image->buffer, -1);
   if (ret == 0) {
      image->dequeued = false;
      image->acquired = false;
   } else {
      if (chain->window->cancelBuffer(chain->window, image->buffer, -1) != 0)
         mesa_loge("panvk: failed to cancel Android buffer after present error");
      image->dequeued = false;
      image->acquired = false;
   }
   simple_mtx_unlock(&chain->lock);

   if (ret != 0)
      return VK_ERROR_OUT_OF_DATE_KHR;

   VkExtent2D extent;
   if (panvk_android_get_extent(chain->window, &extent) != VK_SUCCESS ||
       extent.width != wsi_chain->image_info.create.extent.width ||
       extent.height != wsi_chain->image_info.create.extent.height)
      return VK_SUBOPTIMAL_KHR;

   return VK_SUCCESS;
}

static VkResult
panvk_android_swapchain_destroy(struct wsi_swapchain *wsi_chain,
                                const VkAllocationCallbacks *allocator)
{
   struct panvk_android_swapchain *chain =
      (struct panvk_android_swapchain *)wsi_chain;

   for (uint32_t i = 0; i < chain->image_count; i++) {
      struct panvk_android_image *image = &chain->images[i];
      if (image->dequeued && image->buffer) {
         if (chain->window->cancelBuffer(chain->window, image->buffer,
                                         image->acquire_fence_fd) != 0)
            mesa_loge("panvk: failed to cancel Android swapchain buffer");
         image->acquire_fence_fd = -1;
         image->dequeued = false;
      }
      if (image->base.image != VK_NULL_HANDLE)
         wsi_destroy_image(&chain->base, &image->base);
      if (image->buffer)
         image->buffer->common.decRef(&image->buffer->common);
   }

   simple_mtx_destroy(&chain->lock);
   panvk_android_surface_disconnect(chain->surface);
   ANativeWindow_release(chain->window);
   wsi_swapchain_finish(&chain->base);
   vk_free(allocator, chain);
   return VK_SUCCESS;
}

static VkResult
panvk_android_get_gralloc_usage(VkDevice device,
                                const VkSwapchainCreateInfoKHR *create_info,
                                uint64_t *usage,
                                VkNativeBufferUsage2ANDROID *usage2)
{
   VkResult result;
#if ANDROID_API_LEVEL >= 26
   result = panvk_GetSwapchainGrallocUsage2ANDROID(
      device, create_info->imageFormat, create_info->imageUsage, 0,
      &usage2->consumer, &usage2->producer);
   if (result != VK_SUCCESS)
      return result;
   *usage = usage2->consumer | usage2->producer;
#else
   int gralloc_usage = 0;
   result = panvk_GetSwapchainGrallocUsageANDROID(
      device, create_info->imageFormat, create_info->imageUsage,
      &gralloc_usage);
   if (result != VK_SUCCESS)
      return result;
   *usage = (uint32_t)gralloc_usage;
#endif
   return VK_SUCCESS;
}

static VkResult
panvk_android_surface_create_swapchain(
   VkIcdSurfaceBase *icd_surface, VkDevice device,
   struct wsi_device *wsi, const VkSwapchainCreateInfoKHR *create_info,
   const VkAllocationCallbacks *allocator,
   struct wsi_swapchain **swapchain_out)
{
   struct panvk_android_surface *surface =
      (struct panvk_android_surface *)icd_surface;
   struct panvk_android_swapchain *chain;
   const VkImageCompressionControlEXT *compression_control =
      vk_find_struct_const(create_info->pNext, IMAGE_COMPRESSION_CONTROL_EXT);
   const VkImageFormatListCreateInfo *format_list =
      vk_find_struct_const(create_info->pNext, IMAGE_FORMAT_LIST_CREATE_INFO);
   const VkSwapchainPresentModesCreateInfoKHR *present_modes =
      vk_find_struct_const(create_info->pNext,
                           SWAPCHAIN_PRESENT_MODES_CREATE_INFO_KHR);
   const VkSwapchainPresentScalingCreateInfoKHR *present_scaling =
      vk_find_struct_const(create_info->pNext,
                           SWAPCHAIN_PRESENT_SCALING_CREATE_INFO_KHR);
   const int hal_format =
      create_info->imageFormat == VK_FORMAT_R8G8B8A8_UNORM ?
         HAL_PIXEL_FORMAT_RGBA_8888 :
      create_info->imageFormat == VK_FORMAT_B8G8R8A8_UNORM ?
         HAL_PIXEL_FORMAT_BGRA_8888 : 0;
   const VkSwapchainCreateFlagsKHR supported_flags =
      VK_SWAPCHAIN_CREATE_DEFERRED_MEMORY_ALLOCATION_BIT_KHR |
      VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR;
   bool unsupported_present_mode = false;
   if (present_modes) {
      for (uint32_t i = 0; i < present_modes->presentModeCount; i++)
         unsupported_present_mode |=
            present_modes->pPresentModes[i] != VK_PRESENT_MODE_FIFO_KHR;
   }
   const bool is_g925 = panvk_android_is_g925(wsi);
   const uint32_t max_image_count =
      is_g925 ? PANVK_ANDROID_MAX_SWAPCHAIN_IMAGES : 0;
   const VkSurfaceTransformFlagsKHR supported_transforms =
      VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR |
      (is_g925 ? VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR |
                    VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR |
                    VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR
               : 0);
   int native_transform = 0;
   const bool supported_transform =
      (supported_transforms & create_info->preTransform) &&
      panvk_android_inverse_transform_to_native(create_info->preTransform,
                                                &native_transform);
   if (create_info->minImageCount == 0 ||
       (is_g925 && create_info->minImageCount < 2) ||
       (max_image_count && create_info->minImageCount > max_image_count) ||
       create_info->imageExtent.width == 0 ||
       create_info->imageExtent.height == 0 ||
       create_info->imageExtent.width > INT_MAX ||
       create_info->imageExtent.height > INT_MAX ||
       (is_g925 && (create_info->imageExtent.width > 4096 ||
                    create_info->imageExtent.height > 4096)) ||
       create_info->imageArrayLayers != 1 ||
       !supported_transform ||
       create_info->compositeAlpha != VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR ||
       ((create_info->flags &
         VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR) && !format_list) ||
       (create_info->imageUsage &
        ~(VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
          VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
          VK_IMAGE_USAGE_TRANSFER_DST_BIT |
          VK_IMAGE_USAGE_SAMPLED_BIT)) != 0 ||
       (create_info->flags & ~supported_flags) != 0 ||
       create_info->presentMode != VK_PRESENT_MODE_FIFO_KHR ||
       unsupported_present_mode ||
       (present_scaling &&
        (present_scaling->scalingBehavior != 0 ||
         present_scaling->presentGravityX != 0 ||
         present_scaling->presentGravityY != 0)) ||
       hal_format == 0 ||
       !panvk_android_format_supported(wsi, create_info->imageFormat,
                                       create_info->imageUsage))
      return VK_ERROR_FEATURE_NOT_PRESENT;

   if (compression_control &&
       (compression_control->flags &
        VK_IMAGE_COMPRESSION_FIXED_RATE_EXPLICIT_EXT))
      return VK_ERROR_FORMAT_NOT_SUPPORTED;

   VkResult result = panvk_android_surface_connect(surface);
   if (result != VK_SUCCESS)
      return result;

   size_t size = sizeof(*chain) +
                 create_info->minImageCount * sizeof(chain->images[0]);
   chain = vk_zalloc(allocator, size, 8, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
   if (!chain) {
      panvk_android_surface_disconnect(surface);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }

   chain->base.wsi = wsi;
   chain->base.device = device;
   chain->base.alloc = *allocator;
   chain->base.create_flags = create_info->flags;
   chain->base.blit.type = WSI_SWAPCHAIN_NO_BLIT;
   chain->base.present_mode = VK_PRESENT_MODE_FIFO_KHR;
   chain->base.image_count = create_info->minImageCount;
   chain->base.image_info.create.extent.width = create_info->imageExtent.width;
   chain->base.image_info.create.extent.height = create_info->imageExtent.height;
   chain->base.image_info.explicit_sync = false;
   chain->base.destroy = panvk_android_swapchain_destroy;
   chain->base.get_wsi_image = panvk_android_swapchain_get_image;
   chain->base.acquire_next_image = panvk_android_swapchain_acquire;
   chain->base.queue_present = panvk_android_swapchain_present;
   chain->base.release_images = panvk_android_swapchain_release_images;
   chain->surface = surface;
   chain->window = surface->icd.window;
   chain->image_count = create_info->minImageCount;
   simple_mtx_init(&chain->lock, mtx_plain);
   VK_FROM_HANDLE(vk_device, vk_device, device);
   vk_object_base_init(vk_device, &chain->base.base,
                       VK_OBJECT_TYPE_SWAPCHAIN_KHR);

   /* Android's native-window API uses the EGL connection identifier for both
    * EGL and Vulkan producers. The WSI waits for each acquire fence before use.
    */
   ANativeWindow_acquire(chain->window);

   result = panvk_android_get_gralloc_usage(device, create_info,
                                             &chain->gralloc_usage,
                                             &chain->gralloc_usage2);
   if (result != VK_SUCCESS)
      goto fail;

   if (ANativeWindow_setUsage(chain->window, chain->gralloc_usage) != 0 ||
       native_window_set_buffers_dimensions(
          chain->window, (int)create_info->imageExtent.width,
          (int)create_info->imageExtent.height) != 0 ||
       native_window_set_buffers_format(chain->window, hal_format) != 0)
      goto fail_surface;

   int min_undequeued = 0;
   if (chain->window->query(chain->window, NATIVE_WINDOW_MIN_UNDEQUEUED_BUFFERS,
                            &min_undequeued) != 0 ||
       min_undequeued < 0)
      goto fail_surface;

   if ((is_g925 &&
        ((uint32_t)min_undequeued >= PANVK_ANDROID_MAX_SWAPCHAIN_BUFFERS ||
         chain->image_count >
            PANVK_ANDROID_MAX_SWAPCHAIN_BUFFERS - (uint32_t)min_undequeued)) ||
       chain->image_count > UINT32_MAX - (uint32_t)min_undequeued ||
       native_window_set_buffer_count(
          chain->window, (size_t)chain->image_count + min_undequeued) != 0)
      goto fail_surface;

   for (uint32_t i = 0; i < chain->image_count; i++) {
      struct panvk_android_image *image = &chain->images[i];
      image->base.dma_buf_fd = -1;
      image->acquire_fence_fd = -1;
      for (uint32_t j = 0; j < WSI_ES_COUNT; j++)
         image->base.explicit_sync[j].fd = -1;

      int fence_fd = -1;
      if (chain->window->dequeueBuffer(chain->window, &image->buffer,
                                       &fence_fd) != 0) {
         if (fence_fd >= 0)
            close(fence_fd);
         result = VK_ERROR_SURFACE_LOST_KHR;
         goto fail;
      }
      image->buffer->common.incRef(&image->buffer->common);
      image->dequeued = true;
      image->acquire_fence_fd = fence_fd;
      if (image->buffer->width != (int)create_info->imageExtent.width ||
          image->buffer->height != (int)create_info->imageExtent.height) {
         result = VK_ERROR_OUT_OF_DATE_KHR;
         goto fail;
      }
      if (image->buffer->format != hal_format) {
         result = VK_ERROR_FORMAT_NOT_SUPPORTED;
         goto fail;
      }

      VkNativeBufferANDROID native_buffer = {
         .sType = VK_STRUCTURE_TYPE_NATIVE_BUFFER_ANDROID,
         .handle = image->buffer->handle,
         .stride = image->buffer->stride,
         .format = image->buffer->format,
#if ANDROID_API_LEVEL >= 26
         .usage = 0,
#else
         .usage = (int)chain->gralloc_usage,
#endif
         .usage2 = chain->gralloc_usage2,
         .usage3 = image->buffer->usage,
      };
      VkImageCompressionControlEXT compression_control_copy;
      VkImageFormatListCreateInfo format_list_copy;
      const void *image_pnext = &native_buffer;
      if (compression_control) {
         compression_control_copy = *compression_control;
         compression_control_copy.pNext = image_pnext;
         image_pnext = &compression_control_copy;
      }
      if (format_list) {
         format_list_copy = *format_list;
         format_list_copy.pNext = image_pnext;
         image_pnext = &format_list_copy;
      }
      VkImageCreateInfo image_info = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
         .pNext = image_pnext,
         .flags = (create_info->flags &
                   VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR) ?
                     VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT |
                        VK_IMAGE_CREATE_EXTENDED_USAGE_BIT : 0,
         .imageType = VK_IMAGE_TYPE_2D,
         .format = create_info->imageFormat,
         .extent = {
            create_info->imageExtent.width,
            create_info->imageExtent.height,
            1,
         },
         .mipLevels = 1,
         .arrayLayers = 1,
         .samples = VK_SAMPLE_COUNT_1_BIT,
         .tiling = VK_IMAGE_TILING_OPTIMAL,
         .usage = create_info->imageUsage,
         .sharingMode = create_info->imageSharingMode,
         .queueFamilyIndexCount = create_info->queueFamilyIndexCount,
         .pQueueFamilyIndices = create_info->pQueueFamilyIndices,
         .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
      };

      result = wsi->CreateImage(device, &image_info, allocator,
                                &image->base.image);
      if (result != VK_SUCCESS)
         goto fail;

      const VkBindImageMemoryInfo bind_info = {
         .sType = VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_INFO,
         .pNext = &native_buffer,
         .image = image->base.image,
         .memory = VK_NULL_HANDLE,
      };
      result = vk_device->dispatch_table.BindImageMemory2(device, 1,
                                                          &bind_info);
      if (result != VK_SUCCESS)
         goto fail;
   }

   /* The common present path signals a fence after its semaphore wait. Waiting
    * here keeps the native-window queueBuffer call correctly synchronized.
    */
   if (is_g925) {
      if (native_window_set_buffers_transform(chain->window,
                                              native_transform) != 0) {
         result = VK_ERROR_SURFACE_LOST_KHR;
         goto fail;
      }

      simple_mtx_lock(&surface->lock);
      surface->transform_set = true;
      simple_mtx_unlock(&surface->lock);
   }

   chain->base.sw = true;
   *swapchain_out = &chain->base;
   return VK_SUCCESS;

fail_surface:
   result = VK_ERROR_SURFACE_LOST_KHR;
fail:
   panvk_android_swapchain_destroy(&chain->base, allocator);
   return result;
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_CreateAndroidSurfaceKHR(VkInstance _instance,
                              const VkAndroidSurfaceCreateInfoKHR *create_info,
                              const VkAllocationCallbacks *allocator,
                              VkSurfaceKHR *surface_out)
{
   VK_FROM_HANDLE(panvk_instance, instance, _instance);
   if (!create_info->window)
      return VK_ERROR_NATIVE_WINDOW_IN_USE_KHR;

   const VkAllocationCallbacks *alloc =
      allocator ? allocator : &instance->vk.alloc;
   struct panvk_android_surface *surface =
      vk_zalloc(alloc, sizeof(*surface), 8, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
   if (!surface)
      return VK_ERROR_OUT_OF_HOST_MEMORY;

   surface->icd.base.platform = VK_ICD_WSI_PLATFORM_ANDROID;
   surface->icd.window = create_info->window;
   simple_mtx_init(&surface->lock, mtx_plain);
   ANativeWindow_acquire(surface->icd.window);

   *surface_out = VkIcdSurfaceBase_to_handle(&surface->icd.base);
   return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL
panvk_DestroySurfaceKHR(VkInstance _instance, VkSurfaceKHR surface_handle,
                        const VkAllocationCallbacks *allocator)
{
   VK_FROM_HANDLE(panvk_instance, instance, _instance);
   ICD_FROM_HANDLE(VkIcdSurfaceBase, surface, surface_handle);
   if (!surface)
      return;

   if (surface->platform != VK_ICD_WSI_PLATFORM_ANDROID) {
      wsi_DestroySurfaceKHR(_instance, surface_handle, allocator);
      return;
   }

   struct panvk_android_surface *android_surface =
      (struct panvk_android_surface *)surface;
   if (android_surface->connected) {
      int ret = native_window_api_disconnect(android_surface->icd.window,
                                             NATIVE_WINDOW_API_EGL);
      if (ret != 0)
         mesa_loge("panvk: native window API disconnect failed: %d", ret);
   }
   ANativeWindow_release(android_surface->icd.window);
   simple_mtx_destroy(&android_surface->lock);
   vk_free2(&instance->vk.alloc, allocator, android_surface);
}
#endif

static VKAPI_PTR PFN_vkVoidFunction
panvk_wsi_proc_addr(VkPhysicalDevice physicalDevice, const char *pName)
{
   VK_FROM_HANDLE(panvk_physical_device, pdevice, physicalDevice);
   struct panvk_instance *instance = to_panvk_instance(pdevice->vk.instance);

   return vk_instance_get_proc_addr_unchecked(&instance->vk, pName);
}

static bool
panvk_can_present_on_device(VkPhysicalDevice pdevice, int fd)
{
   drmDevicePtr device;
   if (drmGetDevice2(fd, 0, &device) != 0)
      return false;
   /* Allow on-device presentation for all devices with bus type PLATFORM.
    * Other device types such as PCI or USB should use the PRIME blit path. */
   bool match = device->bustype == DRM_BUS_PLATFORM;

   drmFreeDevice(&device);

   return match;
}

VkResult
panvk_wsi_init(struct panvk_physical_device *physical_device)
{
   struct panvk_instance *instance =
      to_panvk_instance(physical_device->vk.instance);
   VkResult result;

   result = wsi_device_init(&physical_device->wsi_device,
                            panvk_physical_device_to_handle(physical_device),
                            panvk_wsi_proc_addr, &instance->vk.alloc, -1,
                            &instance->drirc.options,
                            &(struct wsi_device_options){.sw_device = false});
   if (result != VK_SUCCESS)
      return result;

#ifdef VK_USE_PLATFORM_ANDROID_KHR
   struct panvk_android_wsi *android_wsi =
      vk_zalloc(&instance->vk.alloc, sizeof(*android_wsi), 8,
                VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE);
   if (!android_wsi) {
      wsi_device_finish(&physical_device->wsi_device, &instance->vk.alloc);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   android_wsi->base.get_support = panvk_android_surface_get_support;
   android_wsi->base.get_capabilities2 =
      panvk_android_surface_get_capabilities2;
   android_wsi->base.get_formats = panvk_android_surface_get_formats;
   android_wsi->base.get_formats2 = panvk_android_surface_get_formats2;
   android_wsi->base.get_present_modes =
      panvk_android_surface_get_present_modes;
   android_wsi->base.get_present_rectangles =
      panvk_android_surface_get_present_rectangles;
   android_wsi->base.create_swapchain =
      panvk_android_surface_create_swapchain;
   physical_device->wsi_device.wsi[VK_ICD_WSI_PLATFORM_ANDROID] =
      &android_wsi->base;
#endif

   physical_device->wsi_device.supports_modifiers = true;
   physical_device->wsi_device.can_present_on_device =
      panvk_can_present_on_device;

   physical_device->vk.wsi_device = &physical_device->wsi_device;

   return VK_SUCCESS;
}

void
panvk_wsi_finish(struct panvk_physical_device *physical_device)
{
   struct panvk_instance *instance =
      to_panvk_instance(physical_device->vk.instance);

   physical_device->vk.wsi_device = NULL;
#ifdef VK_USE_PLATFORM_ANDROID_KHR
   struct panvk_android_wsi *android_wsi =
      (struct panvk_android_wsi *)
         physical_device->wsi_device.wsi[VK_ICD_WSI_PLATFORM_ANDROID];
   vk_free(&instance->vk.alloc, android_wsi);
#endif
   wsi_device_finish(&physical_device->wsi_device, &instance->vk.alloc);
}
