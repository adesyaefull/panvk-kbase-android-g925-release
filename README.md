# PanVK for Mali-G925 — Mesa 27.0.0-devel

PanVK is Mesa's Vulkan driver for Mali GPUs. This Android build targets the **Mali-G925 / Immortalis MC11** using the **Mali Kbase CSF (Command Stream Frontend)** backend. The published ADPKG is an experimental G925 build and is not Vulkan-conformant.

The tracked source files from the local Mesa checkout are uploaded directly at repository root. The existing README and root license/notice files are preserved.

## Target

| Item | G925 source / runtime |
|---|---|
| GPU | Mali-G925 / Immortalis MC11 (`0xd8300010`) |
| Driver | PanVK Kbase CSF; Mesa 27.0.0-devel (capture: `git-38c2493097`) |
| Backend | **CSF only** |
| Architecture coverage | CSF `PAN_ARCH` 10–14 in this source build; the ADPKG is for G925 `PAN_ARCH=13` |
| Not included | Job Manager (JM) and architectures below 10 |
| Kernel interface | Mali Kbase (`/dev/mali0`) |
| Package | Android AArch64, API 31 minimum |
| Vulkan API reported | 1.4.368 |
| Vulkan conformance version | `0.0.0.0` |

The latest local runtime capture found is dated 2026-12-04 and reports `Mesa 27.0.0-devel (git-38c2493097)`. The published source tree is from the local Mesa checkout at base commit `38c249309712a7932f77d4711f5c4a736c15c74a`, including its tracked worktree changes. The capture identifies the base commit but does not establish that every changed source file was present in the captured binary; runtime results below are therefore labeled as capture data, not as verification of every published source change.

### OPTIONAL Emulator PC test setup checklist

> [!IMPORTANT]
> **Before testing PanVK in an Android emulator:**
>
> - Turn **off** the emulator's **DRI3 Extension** and **BCn emulation** options.
> - **Check/enable** the emulator's **Disable KHR present wait** option.
> - **If you observe a RAM leak**, set the emulator's `max_device_memory` to **512 MB**. This is an emulator-side test workaround, not a fix for a PanVK memory leak.
>
> These are emulator settings, separate from PanVK runtime options. Record the emulator version and settings with test results.

## Vulkan extension inventory

<details>
<summary>Show all Vulkan extensions — 205 device + 14 instance</summary>

The names and `specVersion` values below are from the local G925 Mesa 27.0.0-devel capture dated 2026-12-04 (`git-38c2493097`). Advertising an extension does not by itself establish complete feature support or conformance.

### Device extensions (205)

| Extension | specVersion |
|---|---:|
| `VK_ANDROID_external_format_resolve` | 1 |
| `VK_ANDROID_external_memory_android_hardware_buffer` | 5 |
| `VK_ANDROID_native_buffer` | 8 |
| `VK_ARM_rasterization_order_attachment_access` | 1 |
| `VK_ARM_scheduling_controls` | 2 |
| `VK_ARM_shader_core_builtins` | 2 |
| `VK_ARM_shader_core_properties` | 1 |
| `VK_EXT_4444_formats` | 1 |
| `VK_EXT_astc_decode_mode` | 1 |
| `VK_EXT_attachment_feedback_loop_dynamic_state` | 1 |
| `VK_EXT_attachment_feedback_loop_layout` | 2 |
| `VK_EXT_border_color_swizzle` | 1 |
| `VK_EXT_buffer_device_address` | 2 |
| `VK_EXT_calibrated_timestamps` | 2 |
| `VK_EXT_color_write_enable` | 1 |
| `VK_EXT_conditional_rendering` | 2 |
| `VK_EXT_conservative_rasterization` | 1 |
| `VK_EXT_custom_border_color` | 12 |
| `VK_EXT_debug_marker` | 4 |
| `VK_EXT_depth_bias_control` | 1 |
| `VK_EXT_depth_clamp_control` | 1 |
| `VK_EXT_depth_clamp_zero_one` | 1 |
| `VK_EXT_depth_clip_control` | 1 |
| `VK_EXT_depth_clip_enable` | 1 |
| `VK_EXT_descriptor_buffer` | 1 |
| `VK_EXT_descriptor_heap` | 1 |
| `VK_EXT_descriptor_indexing` | 2 |
| `VK_EXT_device_address_binding_report` | 1 |
| `VK_EXT_device_fault` | 2 |
| `VK_EXT_device_memory_report` | 2 |
| `VK_EXT_dynamic_rendering_unused_attachments` | 1 |
| `VK_EXT_extended_dynamic_state` | 1 |
| `VK_EXT_extended_dynamic_state2` | 1 |
| `VK_EXT_extended_dynamic_state3` | 2 |
| `VK_EXT_external_memory_acquire_unmodified` | 1 |
| `VK_EXT_external_memory_dma_buf` | 1 |
| `VK_EXT_frame_boundary` | 1 |
| `VK_EXT_global_priority` | 2 |
| `VK_EXT_global_priority_query` | 1 |
| `VK_EXT_graphics_pipeline_library` | 1 |
| `VK_EXT_hdr_metadata` | 3 |
| `VK_EXT_host_image_copy` | 1 |
| `VK_EXT_host_query_reset` | 1 |
| `VK_EXT_image_2d_view_of_3d` | 1 |
| `VK_EXT_image_compression_control` | 1 |
| `VK_EXT_image_compression_control_swapchain` | 1 |
| `VK_EXT_image_drm_format_modifier` | 2 |
| `VK_EXT_image_robustness` | 1 |
| `VK_EXT_image_sliced_view_of_3d` | 1 |
| `VK_EXT_image_view_min_lod` | 1 |
| `VK_EXT_index_type_uint8` | 1 |
| `VK_EXT_inline_uniform_block` | 1 |
| `VK_EXT_legacy_dithering` | 2 |
| `VK_EXT_line_rasterization` | 1 |
| `VK_EXT_load_store_op_none` | 1 |
| `VK_EXT_map_memory_placed` | 1 |
| `VK_EXT_memory_budget` | 1 |
| `VK_EXT_memory_priority` | 1 |
| `VK_EXT_mesh_shader` | 1 |
| `VK_EXT_multi_draw` | 1 |
| `VK_EXT_multisampled_render_to_single_sampled` | 1 |
| `VK_EXT_mutable_descriptor_type` | 1 |
| `VK_EXT_nested_command_buffer` | 1 |
| `VK_EXT_non_seamless_cube_map` | 1 |
| `VK_EXT_pageable_device_local_memory` | 1 |
| `VK_EXT_physical_device_drm` | 1 |
| `VK_EXT_pipeline_creation_cache_control` | 3 |
| `VK_EXT_pipeline_creation_feedback` | 1 |
| `VK_EXT_pipeline_protected_access` | 1 |
| `VK_EXT_pipeline_robustness` | 1 |
| `VK_EXT_primitive_topology_list_restart` | 1 |
| `VK_EXT_primitives_generated_query` | 1 |
| `VK_EXT_private_data` | 1 |
| `VK_EXT_provoking_vertex` | 1 |
| `VK_EXT_queue_family_foreign` | 1 |
| `VK_EXT_rasterization_order_attachment_access` | 1 |
| `VK_EXT_rgba10x6_formats` | 1 |
| `VK_EXT_robustness2` | 1 |
| `VK_EXT_sampler_filter_minmax` | 2 |
| `VK_EXT_scalar_block_layout` | 1 |
| `VK_EXT_separate_stencil_usage` | 1 |
| `VK_EXT_shader_atomic_float` | 1 |
| `VK_EXT_shader_demote_to_helper_invocation` | 1 |
| `VK_EXT_shader_image_atomic_int64` | 1 |
| `VK_EXT_shader_module_identifier` | 1 |
| `VK_EXT_shader_object` | 1 |
| `VK_EXT_shader_replicated_composites` | 1 |
| `VK_EXT_shader_stencil_export` | 1 |
| `VK_EXT_shader_subgroup_ballot` | 1 |
| `VK_EXT_shader_subgroup_vote` | 1 |
| `VK_EXT_shader_tile_image` | 1 |
| `VK_EXT_shader_uniform_buffer_unsized_array` | 1 |
| `VK_EXT_shader_viewport_index_layer` | 1 |
| `VK_EXT_subgroup_size_control` | 2 |
| `VK_EXT_subpass_merge_feedback` | 2 |
| `VK_EXT_swapchain_maintenance1` | 1 |
| `VK_EXT_texel_buffer_alignment` | 1 |
| `VK_EXT_texture_compression_astc_hdr` | 1 |
| `VK_EXT_tooling_info` | 1 |
| `VK_EXT_transform_feedback` | 1 |
| `VK_EXT_vertex_attribute_divisor` | 3 |
| `VK_EXT_vertex_attribute_robustness` | 1 |
| `VK_EXT_vertex_input_dynamic_state` | 2 |
| `VK_EXT_ycbcr_2plane_444_formats` | 1 |
| `VK_EXT_ycbcr_image_arrays` | 1 |
| `VK_EXT_zero_initialize_device_memory` | 1 |
| `VK_GOOGLE_decorate_string` | 1 |
| `VK_GOOGLE_hlsl_functionality1` | 1 |
| `VK_GOOGLE_user_type` | 1 |
| `VK_INTEL_shader_integer_functions2` | 1 |
| `VK_KHR_16bit_storage` | 1 |
| `VK_KHR_8bit_storage` | 1 |
| `VK_KHR_bind_memory2` | 1 |
| `VK_KHR_buffer_device_address` | 1 |
| `VK_KHR_calibrated_timestamps` | 1 |
| `VK_KHR_compute_shader_derivatives` | 1 |
| `VK_KHR_cooperative_matrix` | 2 |
| `VK_KHR_copy_commands2` | 1 |
| `VK_KHR_copy_memory_indirect` | 1 |
| `VK_KHR_create_renderpass2` | 1 |
| `VK_KHR_dedicated_allocation` | 3 |
| `VK_KHR_depth_clamp_zero_one` | 1 |
| `VK_KHR_depth_stencil_resolve` | 1 |
| `VK_KHR_descriptor_update_template` | 1 |
| `VK_KHR_device_group` | 4 |
| `VK_KHR_draw_indirect_count` | 1 |
| `VK_KHR_driver_properties` | 1 |
| `VK_KHR_dynamic_rendering` | 1 |
| `VK_KHR_dynamic_rendering_local_read` | 1 |
| `VK_KHR_extended_flags` | 1 |
| `VK_KHR_external_fence` | 1 |
| `VK_KHR_external_fence_fd` | 1 |
| `VK_KHR_external_memory` | 1 |
| `VK_KHR_external_memory_fd` | 1 |
| `VK_KHR_external_semaphore` | 1 |
| `VK_KHR_external_semaphore_fd` | 1 |
| `VK_KHR_format_feature_flags2` | 2 |
| `VK_KHR_fragment_shading_rate` | 2 |
| `VK_KHR_get_memory_requirements2` | 1 |
| `VK_KHR_global_priority` | 1 |
| `VK_KHR_image_format_list` | 1 |
| `VK_KHR_imageless_framebuffer` | 1 |
| `VK_KHR_incremental_present` | 2 |
| `VK_KHR_index_type_uint8` | 1 |
| `VK_KHR_internally_synchronized_queues` | 1 |
| `VK_KHR_line_rasterization` | 1 |
| `VK_KHR_load_store_op_none` | 1 |
| `VK_KHR_maintenance1` | 2 |
| `VK_KHR_maintenance10` | 1 |
| `VK_KHR_maintenance11` | 1 |
| `VK_KHR_maintenance2` | 1 |
| `VK_KHR_maintenance3` | 1 |
| `VK_KHR_maintenance4` | 2 |
| `VK_KHR_maintenance5` | 1 |
| `VK_KHR_maintenance6` | 1 |
| `VK_KHR_maintenance7` | 1 |
| `VK_KHR_maintenance8` | 1 |
| `VK_KHR_maintenance9` | 1 |
| `VK_KHR_map_memory2` | 1 |
| `VK_KHR_multiview` | 1 |
| `VK_KHR_pipeline_binary` | 1 |
| `VK_KHR_pipeline_executable_properties` | 1 |
| `VK_KHR_pipeline_library` | 1 |
| `VK_KHR_present_id` | 1 |
| `VK_KHR_present_id2` | 1 |
| `VK_KHR_push_descriptor` | 2 |
| `VK_KHR_relaxed_block_layout` | 1 |
| `VK_KHR_robustness2` | 1 |
| `VK_KHR_sampler_mirror_clamp_to_edge` | 3 |
| `VK_KHR_sampler_ycbcr_conversion` | 14 |
| `VK_KHR_separate_depth_stencil_layouts` | 1 |
| `VK_KHR_shader_atomic_int64` | 1 |
| `VK_KHR_shader_clock` | 1 |
| `VK_KHR_shader_constant_data` | 1 |
| `VK_KHR_shader_draw_parameters` | 1 |
| `VK_KHR_shader_expect_assume` | 1 |
| `VK_KHR_shader_float16_int8` | 1 |
| `VK_KHR_shader_float_controls` | 4 |
| `VK_KHR_shader_float_controls2` | 1 |
| `VK_KHR_shader_fma` | 1 |
| `VK_KHR_shader_integer_dot_product` | 1 |
| `VK_KHR_shader_maximal_reconvergence` | 1 |
| `VK_KHR_shader_non_semantic_info` | 1 |
| `VK_KHR_shader_quad_control` | 1 |
| `VK_KHR_shader_relaxed_extended_instruction` | 1 |
| `VK_KHR_shader_subgroup_extended_types` | 1 |
| `VK_KHR_shader_subgroup_rotate` | 2 |
| `VK_KHR_shader_subgroup_uniform_control_flow` | 1 |
| `VK_KHR_shader_terminate_invocation` | 1 |
| `VK_KHR_shader_untyped_pointers` | 1 |
| `VK_KHR_spirv_1_4` | 1 |
| `VK_KHR_storage_buffer_storage_class` | 1 |
| `VK_KHR_swapchain` | 70 |
| `VK_KHR_swapchain_maintenance1` | 1 |
| `VK_KHR_swapchain_mutable_format` | 1 |
| `VK_KHR_synchronization2` | 1 |
| `VK_KHR_timeline_semaphore` | 2 |
| `VK_KHR_unified_image_layouts` | 1 |
| `VK_KHR_uniform_buffer_standard_layout` | 1 |
| `VK_KHR_variable_pointers` | 1 |
| `VK_KHR_vertex_attribute_divisor` | 1 |
| `VK_KHR_vulkan_memory_model` | 3 |
| `VK_KHR_workgroup_memory_explicit_layout` | 1 |
| `VK_KHR_zero_initialize_workgroup_memory` | 1 |
| `VK_VALVE_mutable_descriptor_type` | 1 |

### Instance extensions (14)

| Extension | specVersion |
|---|---:|
| `VK_EXT_debug_report` | 10 |
| `VK_EXT_debug_utils` | 2 |
| `VK_EXT_headless_surface` | 1 |
| `VK_EXT_surface_maintenance1` | 1 |
| `VK_EXT_swapchain_colorspace` | 5 |
| `VK_KHR_android_surface` | 6 |
| `VK_KHR_device_group_creation` | 1 |
| `VK_KHR_external_fence_capabilities` | 1 |
| `VK_KHR_external_memory_capabilities` | 1 |
| `VK_KHR_external_semaphore_capabilities` | 1 |
| `VK_KHR_get_physical_device_properties2` | 2 |
| `VK_KHR_get_surface_capabilities2` | 1 |
| `VK_KHR_surface` | 25 |
| `VK_KHR_surface_maintenance1` | 1 |
</details>

This inventory reflects extensions returned by that local runtime capture and may differ across Android or WSI configurations.

## Credits

Credits and source references for the driver work:

- **Mesa source:** [Mesa upstream](https://gitlab.freedesktop.org/mesa/mesa), base commit [`e2d83eff1c715abf1bbad64fd0607a048c1336e6`](https://gitlab.freedesktop.org/mesa/mesa/-/tree/e2d83eff1c715abf1bbad64fd0607a048c1336e6).
- **Local source tree:** [HicirTech/mesa-for-Dimensity](https://github.com/HicirTech/mesa-for-Dimensity); its tracked source files are uploaded at this repository's root.
- **Mali PanVK reference:** [JimVulkan/mali-panvk](https://github.com/JimVulkan/mali-panvk).
- **Earlier G925 project / Mesa predecessor:** [adesyaefull/panvk-kbase-android-g925](https://github.com/adesyaefull/panvk-kbase-android-g925) documents the experimental Mali-G925 (`PAN_ARCH=13`) Kbase CSF work, based on the G615 Kbase CSF beta.8 foundation from [zenithblue-oss/panvk-kbase-android](https://github.com/zenithblue-oss/panvk-kbase-android). Its README identifies Mesa commit [`5a07217f034b3e50d8c7c7794f97a2df1742613b`](https://gitlab.freedesktop.org/mesa/mesa/-/tree/5a07217f034b3e50d8c7c7794f97a2df1742613b) as its source base. This Mesa 27.0.0-devel publication uses the newer Mesa base above and is a separate source snapshot, not a continuation of that repository’s Git history.
- **Kbase project foundation:** [zenithblue-oss/panvk-kbase-android](https://github.com/zenithblue-oss/panvk-kbase-android).
- **CSF / Valhall reference:** [wonderkast02/panvk-g720-kbase-csf](https://github.com/wonderkast02/panvk-g720-kbase-csf/tree/d9cbb91e5df720f0a62c4b5010d96c327aec315f).
- **Additional Kbase/PanVK development history and references:** [nangitagamer777-art/PanVK-kbase](https://github.com/nangitagamer777-art/PanVK-kbase), [nangitagamer777-art/Panvk_Kmod](https://github.com/nangitagamer777-art/Panvk_Kmod), and [leegao/mesa-funnymdzz](https://github.com/leegao/mesa-funnymdzz).
- **BC texture transcode implementation reference:** [GunaCharanTeja/panvk-kbase-android](https://github.com/GunaCharanTeja/panvk-kbase-android); selected implementation work was adapted for this source tree.
- **Optional BC compatibility reference:** [leegao/bcn_layer](https://github.com/leegao/bcn_layer/tree/50993a2d51772567de9c36de4d523652773f0899), pinned to commit `50993a2d51772567de9c36de4d523652773f0899`; reference only, not bundled.
- **Kbase UAPI/register headers:** [Arm Mali software](https://github.com/ARM-software) and the other original authors named in the respective source headers.

These are direct links to project and source references. Credits identify foundations and specific references; they do not claim every referenced repository is bundled or that every source file was copied. Mesa, Arm UAPI, and third-party components keep their own copyright and license terms. See [THIRD_PARTY_NOTICES.md](./THIRD_PARTY_NOTICES.md) for provenance and license details.

## History and support
- [Report an issue](https://github.com/adesyaefull/panvk-kbase-android-g925-release/issues/new) — include the exact driver build, reproduction steps, and relevant logs.
- Support if you like my work: https://sociabuzz.com/adesyaefull/tribe
