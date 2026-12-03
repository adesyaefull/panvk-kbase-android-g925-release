/*
 * Copyright © 2024 Collabora Ltd.
 * Copyright © 2025 Arm Ltd.
 * Copyright © 2026 Google LLC
 * SPDX-License-Identifier: MIT
 */

#include <assert.h>
#include <fcntl.h>
#include <stdbool.h>
#include <string.h>
#include <unistd.h>

#include "util/macros.h"
#include "util/mesa-blake3.h"

#include "vk_descriptor_update_template.h"
#include "vk_descriptors.h"
#include "vk_format.h"
#include "vk_log.h"
#include "vk_util.h"
#include "vk_ycbcr_conversion.h"

#include "util/bitset.h"

#include "genxml/gen_macros.h"

#include "panvk_descriptor_set_layout.h"
#include "panvk_device.h"
#include "panvk_entrypoints.h"
#include "panvk_image.h"
#include "panvk_macros.h"
#include "panvk_priv_bo.h"
#include "panvk_sampler.h"

#define PANVK_MAX_DESCS_PER_SET (1 << 24)

static void
panvk_descriptor_set_layout_destroy(
   struct vk_device *vk_device, struct vk_descriptor_set_layout *vk_layout)
{
   struct panvk_device *device =
      container_of(vk_device, struct panvk_device, vk);
   struct panvk_descriptor_set_layout *layout =
      container_of(vk_layout, struct panvk_descriptor_set_layout, vk);

   if (layout->embedded_samplers_bo)
      panvk_priv_bo_unref(layout->embedded_samplers_bo);

   vk_descriptor_set_layout_destroy(vk_device, vk_layout);
}

static bool
is_texture(VkDescriptorType type)
{
   switch (type) {
   case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
   case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
   case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT:
   case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
   case VK_DESCRIPTOR_TYPE_MUTABLE_EXT:
      return true;

   default:
      return false;
   }
}

static bool
is_sampler(VkDescriptorType type)
{
   switch (type) {
   case VK_DESCRIPTOR_TYPE_SAMPLER:
   case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
   case VK_DESCRIPTOR_TYPE_MUTABLE_EXT:
      return true;

   default:
      return false;
   }
}

static bool
binding_has_immutable_samplers(const VkDescriptorSetLayoutBinding *binding)
{
   return is_sampler(binding->descriptorType) &&
      binding->pImmutableSamplers != NULL;
}

static void
set_immutable_sampler(struct panvk_descriptor_set_binding_layout *binding_layout,
                      uint32_t index, struct panvk_sampler *sampler)
{
   binding_layout->immutable_samplers[index] = sampler;
   if (!sampler->vk.ycbcr_conversion)
      return;

   const unsigned yuv_tex_count = panvk_image_get_tex_count(
      PAN_ARCH, sampler->vk.ycbcr_conversion->state.format);
   binding_layout->textures_per_desc =
      MAX2(yuv_tex_count, binding_layout->textures_per_desc);
   binding_layout->samplers_per_desc =
      MAX2(sampler->desc_count, binding_layout->samplers_per_desc);
}

VkResult
panvk_per_arch(CreateDescriptorSetLayout)(
   VkDevice _device, const VkDescriptorSetLayoutCreateInfo *pCreateInfo,
   const VkAllocationCallbacks *pAllocator, VkDescriptorSetLayout *pSetLayout)
{
   VK_FROM_HANDLE(panvk_device, device, _device);
   unsigned num_bindings = 0;
   VkResult result;
   struct vk_sorted_bindings *sorted;

   result = vk_create_sorted_bindings(&device->vk, pCreateInfo, pAllocator, &sorted);
   if (result != VK_SUCCESS)
      return panvk_error(device, result);

   const VkDescriptorSetLayoutBinding *bindings = sorted->bindings;
   if (sorted->count) {
      num_bindings = bindings[sorted->count - 1].binding + 1;
   }

   unsigned immutable_sampler_count = 0;
   for (uint32_t j = 0; j < sorted->count; j++) {
      const VkDescriptorSetLayoutBinding *binding = &bindings[j];

      /* From the Vulkan 1.1.97 spec for VkDescriptorSetLayoutBinding:
       *
       *    "If descriptorType specifies a VK_DESCRIPTOR_TYPE_SAMPLER or
       *    VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER type descriptor, then
       *    pImmutableSamplers can be used to initialize a set of immutable
       *    samplers. [...]  If descriptorType is not one of these descriptor
       *    types, then pImmutableSamplers is ignored.
       *
       * We need to be careful here and only parse pImmutableSamplers if we
       * have one of the right descriptor types.
       */
      if (binding_has_immutable_samplers(binding))
         immutable_sampler_count += binding->descriptorCount;
   }

   VK_MULTIALLOC(ma);
   VK_MULTIALLOC_DECL(&ma, struct panvk_descriptor_set_layout, layout, 1);
   VK_MULTIALLOC_DECL(&ma, struct panvk_descriptor_set_binding_layout,
                      binding_layouts, num_bindings);
   VK_MULTIALLOC_DECL(&ma, struct panvk_sampler *, samplers,
                      immutable_sampler_count);

   if (!vk_descriptor_set_layout_multizalloc(&device->vk, &ma, pCreateInfo)) {
      vk_destroy_sorted_bindings(&device->vk, pAllocator, sorted);
      return panvk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);
   }

   layout->flags = pCreateInfo->flags;
   layout->vk.destroy = panvk_descriptor_set_layout_destroy;
   layout->bindings = binding_layouts;
   layout->binding_count = num_bindings;

   unsigned desc_idx = 0;
   unsigned dyn_buf_idx = 0;
   uint32_t dyn_ssbos = 0;
   for (unsigned i = 0; i < sorted->count; i++) {
      const VkDescriptorSetLayoutBinding *binding = &bindings[i];
      struct panvk_descriptor_set_binding_layout *binding_layout =
         &layout->bindings[binding->binding];

      if (binding->descriptorCount == 0)
         continue;

      binding_layout->type = binding->descriptorType;
      binding_layout->flags = sorted->flags[i];

      if (binding_layout->type == VK_DESCRIPTOR_TYPE_INLINE_UNIFORM_BLOCK) {
         binding_layout->desc_count =
            (layout->flags &
             VK_DESCRIPTOR_SET_LAYOUT_CREATE_DESCRIPTOR_BUFFER_BIT_EXT)
               ? DIV_ROUND_UP(binding->descriptorCount, PANVK_DESCRIPTOR_SIZE)
               : panvk_get_iub_desc_count(binding->descriptorCount);
      } else {
         binding_layout->desc_count = binding->descriptorCount;
      }

      if (is_texture(binding_layout->type))
         binding_layout->textures_per_desc = 1;

      if (is_sampler(binding_layout->type))
         binding_layout->samplers_per_desc = 1;

#if PAN_ARCH >= 9
      if ((layout->flags &
           VK_DESCRIPTOR_SET_LAYOUT_CREATE_DESCRIPTOR_BUFFER_BIT_EXT) &&
          binding_layout->type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) {
         binding_layout->textures_per_desc = PANVK_MAX_PLANES;
         binding_layout->samplers_per_desc = PANVK_MAX_PLANES;
      }
#endif

      if (binding_has_immutable_samplers(binding)) {
         binding_layout->immutable_samplers = samplers;
         samplers += binding->descriptorCount;
         for (uint32_t j = 0; j < binding->descriptorCount; j++) {
            VK_FROM_HANDLE(panvk_sampler, sampler,
                           binding->pImmutableSamplers[j]);
            set_immutable_sampler(binding_layout, j, sampler);
         }
      }

      if (vk_descriptor_type_is_dynamic(binding_layout->type)) {
         binding_layout->desc_idx = dyn_buf_idx;
         if (binding_layout->type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC)
            dyn_ssbos |= BITFIELD_RANGE(dyn_buf_idx, binding->descriptorCount);
         dyn_buf_idx += binding_layout->desc_count;
      } else {
         binding_layout->desc_idx = desc_idx;
         desc_idx += panvk_get_desc_stride(binding_layout) *
                     binding_layout->desc_count;
      }
   }

   layout->desc_count = desc_idx;
   layout->dyn_buf_count = dyn_buf_idx;
   layout->dyn_ssbos = dyn_ssbos;

   struct mesa_blake3 hash_ctx;
   _mesa_blake3_init(&hash_ctx);

   _mesa_blake3_update(&hash_ctx, &layout->binding_count,
                       sizeof(layout->binding_count));
   _mesa_blake3_update(&hash_ctx, &layout->desc_count,
                       sizeof(layout->desc_count));
   _mesa_blake3_update(&hash_ctx, &layout->dyn_buf_count,
                       sizeof(layout->dyn_buf_count));

   for (uint32_t b = 0; b < num_bindings; b++) {
      _mesa_blake3_update(&hash_ctx, &layout->bindings[b].type,
                          sizeof(layout->bindings[b].type));
      _mesa_blake3_update(&hash_ctx, &layout->bindings[b].flags,
                          sizeof(layout->bindings[b].flags));
      _mesa_blake3_update(&hash_ctx, &layout->bindings[b].desc_count,
                          sizeof(layout->bindings[b].desc_count));
      _mesa_blake3_update(&hash_ctx, &layout->bindings[b].textures_per_desc,
                          sizeof(layout->bindings[b].textures_per_desc));
      _mesa_blake3_update(&hash_ctx, &layout->bindings[b].samplers_per_desc,
                          sizeof(layout->bindings[b].samplers_per_desc));

      if (layout->bindings[b].immutable_samplers != NULL) {
         for (uint32_t i = 0; i < layout->bindings[b].desc_count; i++) {
            const struct panvk_sampler *sampler =
               layout->bindings[b].immutable_samplers[i];

            /* We zalloc the object, so it's safe to hash the whole thing */
            if (sampler != NULL && sampler->vk.ycbcr_conversion != NULL)
               _mesa_blake3_update(&hash_ctx,
                                   &sampler->vk.ycbcr_conversion->state,
                                   sizeof(sampler->vk.ycbcr_conversion->state));
         }
      }
   }

   _mesa_blake3_final(&hash_ctx, layout->vk.blake3);

   if (layout->flags &
       VK_DESCRIPTOR_SET_LAYOUT_CREATE_EMBEDDED_IMMUTABLE_SAMPLERS_BIT_EXT) {
      const uint64_t size =
         (uint64_t)layout->desc_count * PANVK_DESCRIPTOR_SIZE;
      result = panvk_priv_bo_create(
         device, size,
         panvk_device_adjust_bo_flags(device, PAN_KMOD_BO_FLAG_WB_MMAP),
         VK_SYSTEM_ALLOCATION_SCOPE_OBJECT, "Embedded immutable samplers",
         &layout->embedded_samplers_bo);
      if (result != VK_SUCCESS) {
         vk_destroy_sorted_bindings(&device->vk, pAllocator, sorted);
         vk_descriptor_set_layout_unref(&device->vk, &layout->vk);
         return result;
      }

      memset(layout->embedded_samplers_bo->addr.host, 0, size);
      for (uint32_t b = 0; b < layout->binding_count; b++) {
         const struct panvk_descriptor_set_binding_layout *binding =
            &layout->bindings[b];
         if (!binding->immutable_samplers)
            continue;

         for (uint32_t i = 0; i < binding->desc_count; i++) {
            const struct panvk_sampler *sampler =
               binding->immutable_samplers[i];
            assert(sampler->desc_count == 1);
            const uint32_t desc_idx =
               panvk_get_desc_index(binding, i, NO_SUBDESC);
            memcpy((uint8_t *)layout->embedded_samplers_bo->addr.host +
                      desc_idx * PANVK_DESCRIPTOR_SIZE,
                   &sampler->descs[0], PANVK_DESCRIPTOR_SIZE);
         }
      }
      panvk_priv_bo_flush(layout->embedded_samplers_bo, 0, size);
   }

   vk_destroy_sorted_bindings(&device->vk, pAllocator, sorted);
   *pSetLayout = panvk_descriptor_set_layout_to_handle(layout);

   return VK_SUCCESS;
}

static bool
is_supported_mutable_type(VkDescriptorType t)
{
   switch (t) {
      case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
      case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
      case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
      case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
      case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
      case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
         return true;
      default:
         return false;
   }
}

static bool
is_mutable_type_list_supported(const VkMutableDescriptorTypeListEXT *const lst)
{
   for (uint32_t i = 0; i < lst->descriptorTypeCount; i++) {
      if (!is_supported_mutable_type(lst->pDescriptorTypes[i]))
         return false;
   }
   return true;
}

void
panvk_per_arch(GetDescriptorSetLayoutSupport)(
   VkDevice _device, const VkDescriptorSetLayoutCreateInfo *pCreateInfo,
   VkDescriptorSetLayoutSupport *pSupport)
{
   const VkDescriptorSetLayoutBindingFlagsCreateInfo *binding_flags =
      vk_find_struct_const(pCreateInfo->pNext,
                           DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO);
   VkDescriptorSetVariableDescriptorCountLayoutSupport *var_desc_count =
      vk_find_struct(pSupport->pNext,
                     DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_LAYOUT_SUPPORT);

   const VkMutableDescriptorTypeCreateInfoEXT *mut_info = vk_find_struct_const(
      pCreateInfo->pNext, MUTABLE_DESCRIPTOR_TYPE_CREATE_INFO_EXT);

   pSupport->supported = false;

   const bool descriptor_buffer =
      pCreateInfo->flags &
      VK_DESCRIPTOR_SET_LAYOUT_CREATE_DESCRIPTOR_BUFFER_BIT_EXT;
#if PAN_ARCH < 9
   if (descriptor_buffer)
      return;
#else
   if (descriptor_buffer &&
       (pCreateInfo->flags &
        VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR))
      return;
#endif
   const bool embedded_immutable_samplers =
      pCreateInfo->flags &
      VK_DESCRIPTOR_SET_LAYOUT_CREATE_EMBEDDED_IMMUTABLE_SAMPLERS_BIT_EXT;
   if (embedded_immutable_samplers && !descriptor_buffer)
      return;

   unsigned desc_count = 0, dyn_buf_count = 0, non_variable_count = 0,
            variable_stride = 0;
   unsigned embedded_sampler_bindings = 0;
   unsigned embedded_sampler_count = 0;
   VkDescriptorType variable_type = {0};
   for (unsigned i = 0; i < pCreateInfo->bindingCount; i++) {
      const VkDescriptorSetLayoutBinding *binding = &pCreateInfo->pBindings[i];
      VkDescriptorType type = binding->descriptorType;
      VkDescriptorBindingFlags flags =
         binding_flags && binding_flags->bindingCount > 0 ?
         binding_flags->pBindingFlags[i] : 0;

      if (embedded_immutable_samplers) {
         if (type != VK_DESCRIPTOR_TYPE_SAMPLER ||
             !binding_has_immutable_samplers(binding) ||
             (flags & VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT))
            return;

         embedded_sampler_bindings++;
         embedded_sampler_count += binding->descriptorCount;
         if (embedded_sampler_bindings >
                MAX_EMBEDDED_IMMUTABLE_SAMPLER_BINDINGS ||
             embedded_sampler_count > MAX_EMBEDDED_IMMUTABLE_SAMPLERS)
            return;

         for (uint32_t j = 0; j < binding->descriptorCount; j++) {
            VK_FROM_HANDLE(panvk_sampler, sampler,
                           binding->pImmutableSamplers[j]);
            if (sampler->desc_count != 1)
               return;
         }
      }

      if (vk_descriptor_type_is_dynamic(type)) {
         if (descriptor_buffer)
            return;
         dyn_buf_count += binding->descriptorCount;
         continue;
      }

      if (binding->descriptorType == VK_DESCRIPTOR_TYPE_MUTABLE_EXT) {
         if (descriptor_buffer)
            return;
         /* VUID-VkDescriptorSetLayoutCreateInfo-pBindings-07303 */
         assert(mut_info->mutableDescriptorTypeListCount > i);
         if (!is_mutable_type_list_supported(
                &mut_info->pMutableDescriptorTypeLists[i])) {
            pSupport->supported = false;
            return;
         }
      }

      unsigned textures_per_desc = is_texture(type) ? 1 : 0;
      unsigned samplers_per_desc = is_sampler(type) ? 1 : 0;
      if (binding_has_immutable_samplers(binding)) {
         for (uint32_t j = 0; j < binding->descriptorCount; j++) {
            VK_FROM_HANDLE(panvk_sampler, sampler,
                           binding->pImmutableSamplers[j]);
            if (!sampler->vk.ycbcr_conversion)
               continue;

            const unsigned yuv_tex_count = panvk_image_get_tex_count(
               PAN_ARCH, sampler->vk.ycbcr_conversion->state.format);
            textures_per_desc = MAX2(yuv_tex_count, textures_per_desc);
            samplers_per_desc =
               MAX2(sampler->desc_count, samplers_per_desc);
         }
      }

#if PAN_ARCH >= 9
      if (descriptor_buffer &&
          type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) {
         textures_per_desc = PANVK_MAX_PLANES;
         samplers_per_desc = PANVK_MAX_PLANES;
      }
#endif

      const struct panvk_descriptor_set_binding_layout layout = {
         .type = type,
         .textures_per_desc = textures_per_desc,
         .samplers_per_desc = samplers_per_desc,
      };

      unsigned stride = panvk_get_desc_stride(&layout);
      unsigned binding_desc_count = binding->descriptorCount;
      bool has_variable_count =
         flags & VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT;

      if (has_variable_count) {
         /* From the Vulkan 1.4.318 spec for
          * VkDescriptorSetLayoutBindingFlagsCreateInfo:
          *
          *    "If an element of pBindingFlags includes
          *    VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT, then it
          *    must be the element with the highest binding number"
          *
          * Which implies only a single binding can have a variable count.
          */
         assert(!variable_stride);

         if (binding_desc_count == 0) {
            /* From the Vulkan 1.4.318 spec for
             * VkDescriptorSetVariableDescriptorCountLayoutSupport:
             *
             *    "For the purposes of this command, a variable-sized
             *    descriptor binding with a descriptorCount of zero is treated
             *    as having a descriptorCount of four if descriptorType is
             *    VK_DESCRIPTOR_TYPE_INLINE_UNIFORM_BLOCK, or one otherwise,
             *    and thus the binding is not ignored and the maximum
             *    descriptor count will be returned."
             */
            binding_desc_count =
               type == VK_DESCRIPTOR_TYPE_INLINE_UNIFORM_BLOCK ? 4 : 1;
         }

         variable_type = type;
         variable_stride = stride;
         assert(variable_stride);
      }

      unsigned count;
      if (type == VK_DESCRIPTOR_TYPE_INLINE_UNIFORM_BLOCK) {
         count = descriptor_buffer
                    ? DIV_ROUND_UP(binding_desc_count, PANVK_DESCRIPTOR_SIZE)
                    : panvk_get_iub_desc_count(binding_desc_count);
      } else {
         count = stride * binding_desc_count;
      }

      desc_count += count;

      if (!has_variable_count)
         non_variable_count += count;
   }

   if (desc_count > PANVK_MAX_DESCS_PER_SET ||
       dyn_buf_count > MAX_DYNAMIC_BUFFERS ||
       (embedded_immutable_samplers && embedded_sampler_bindings == 0))
      return;

   pSupport->supported = true;

   if (!var_desc_count)
      return;

   var_desc_count->maxVariableDescriptorCount = 0;

   if (!variable_stride)
      return;

   if (variable_type == VK_DESCRIPTOR_TYPE_INLINE_UNIFORM_BLOCK) {
      /* Maximum byte size for inline uniform block */
      unsigned available_size = descriptor_buffer
         ? (PANVK_MAX_DESCS_PER_SET - non_variable_count) *
              PANVK_DESCRIPTOR_SIZE
         : panvk_get_iub_size(PANVK_MAX_DESCS_PER_SET - non_variable_count);
      var_desc_count->maxVariableDescriptorCount =
         MIN2(available_size, MAX_INLINE_UNIFORM_BLOCK_SIZE) & ~3;
   } else {
      /* Maximum descriptor count for any other descriptor type */
      var_desc_count->maxVariableDescriptorCount =
         (PANVK_MAX_DESCS_PER_SET - non_variable_count) / variable_stride;
   }
}

#if PAN_ARCH >= 9
VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(GetDescriptorSetLayoutSizeEXT)(
   VkDevice device, VkDescriptorSetLayout _layout,
   VkDeviceSize *pLayoutSizeInBytes)
{
   VK_FROM_HANDLE(panvk_descriptor_set_layout, layout, _layout);

   assert(layout->flags &
          VK_DESCRIPTOR_SET_LAYOUT_CREATE_DESCRIPTOR_BUFFER_BIT_EXT);
   *pLayoutSizeInBytes =
      (VkDeviceSize)layout->desc_count * PANVK_DESCRIPTOR_SIZE;
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(GetDescriptorSetLayoutBindingOffsetEXT)(
   VkDevice device, VkDescriptorSetLayout _layout, uint32_t binding,
   VkDeviceSize *pOffset)
{
   VK_FROM_HANDLE(panvk_descriptor_set_layout, layout, _layout);

   assert(layout->flags &
          VK_DESCRIPTOR_SET_LAYOUT_CREATE_DESCRIPTOR_BUFFER_BIT_EXT);
   assert(binding < layout->binding_count);
   *pOffset =
      (VkDeviceSize)layout->bindings[binding].desc_idx * PANVK_DESCRIPTOR_SIZE;
}
#endif
