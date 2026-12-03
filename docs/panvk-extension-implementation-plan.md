# PanVK capabilities missing from the reference comparison

This note lists only capabilities reported by the reference dump but absent or
false in our Android build. It compares `vulkan-info.json` with
`vulkan-info (2).json`. The dump predates the latest source changes, so the
extension counts are historical projections, not a fresh runtime capture.

## Missing device extensions

These three reference device extensions remain unavailable in the Android WSI
build because Android presentation-completion feedback is not implemented:

| Missing device extension |
|---|
| `VK_EXT_present_timing` |
| `VK_KHR_present_wait` |
| `VK_KHR_present_wait2` |

## Implemented Android WSI extensions

The Android source now enables the four instance extensions from the comparison
and implements the device extensions below. This is source-level status only;
the Android runtime dump has not yet been recaptured.

| Scope | Extensions |
|---|---|
| Instance | `VK_EXT_surface_maintenance1`, `VK_EXT_swapchain_colorspace`, `VK_KHR_get_surface_capabilities2`, `VK_KHR_surface_maintenance1` |
| Device | `VK_KHR_incremental_present`, `VK_KHR_present_id`, `VK_KHR_present_id2`, `VK_KHR_swapchain_mutable_format`, `VK_KHR_swapchain_maintenance1`, `VK_EXT_swapchain_maintenance1` |

Android reports only FIFO present mode and no scaling/gravity. Incremental
present damage regions are accepted, while Android's native-window backend
continues to queue the complete swapchain buffer.

## Missing or false feature bits

The current source implements the feature bits from the captured comparison
for depth bounds, shader point size, shader resource minimum LOD, variable
multisample rate, inherited queries, ASTC shared-exponent decode, dynamic
patch control points, and shader objects. The present-related bits below
Present timing and present-wait features remain unavailable in Android because
the native-window backend does not report presentation completion or timestamps.

| Feature group | Missing feature bits in the Android build |
|---|---|
| Present timing | `presentTiming`, `presentAtAbsoluteTime`, `presentAtRelativeTime` |
| Present wait | `presentWait`, `presentWait2` |

## Additional optimization items

These optimization identifiers were requested for tracking. Their intended
behavior and implementation status still need to be established before
implementation.

| Optimization item |
|---|
| `DM_VK_MALI_READBACK_OPT` |
| `DM_VK_BAR_KEEP` |
| `DM_VK_BAR_NARROW` |
| `UPLOAD_OPT` |
| `ARCH_OPT` |
| `DM_VK_MALI_STAGING` |
