# `dxvk-native` 1.9.2b Android / Mali Patches

Patches in this directory are applied on top of `Joshua-Ashton/dxvk-native` at
pinned tag `native-1.9.2b` (`c8dc91fabd00cac11d697ccf07426e798393cd40`) by
`scripts/build_android_deps.sh`.

## `0001-dxvk-native-1.9.2b-mali-android.patch`
- **Upstream source:** `brayan6264/dxvk-mali-android`
  commit `3526bef8b646aa0e9381691d85bd29ebc8577a42`
  (`patches/dxvk-native-1.9.2b-mali-android.patch`)
- **License:** zlib (same as DXVK and `dxvk-native`)
- **What it provides:**
  - SDL3 WSI backend (`include/native/wsi/native_sdl3.h`, `SDL_Vulkan_CreateSurface`
    for Android `ANativeWindow`, `SDL_Vulkan_GetInstanceExtensions`)
  - Mali specialization-constant bool-vector workaround (prevents unbound-texture
    select miscompilation returning black textures)
  - Android `VK_SUBOPTIMAL_KHR` swapchain churn fix
  - Optional Vulkan 1.1 features for Mali GPUs (`textureCompressionBC`,
    `shaderClipDistance`, `shaderCullDistance`, `fillModeNonSolid`, `multiViewport`)
  - ARM64 `yield` / `__builtin_ctz` guards, bad mip/layer image-view range guard,
    and `-fvisibility=hidden -fvisibility-inlines-hidden`

## `0002-mali-perf-tuning.patch`
- **Local patch** (Android-only `#ifdef __ANDROID__` guards):
  - Drops `VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT` on concrete (non-typeless),
    non-UAV, single-sample, non-backbuffer D3D11 textures so ARM Mali AFBC
    compression stays enabled on `R8G8B8A8_UNORM`/`SRGB` render targets while
    preserving `DXGI_USAGE_BACK_BUFFER` mutability (Spelunky 2 creates an SRGB
    RTV on the UNORM swapchain backbuffer).
  - Disables `robustBufferAccess`, `shaderDemoteToHelperInvocation`, and
    `useSubgroupOpsForEarlyDiscard` for faster fragment execution on Mali.
  - Exports `dxvk_android_get_queue_submit_count()` from `dxvk_cmdlist.cpp`
    so `[profile]` can report `submits=` (`vkQueueSubmit` calls per frame).
