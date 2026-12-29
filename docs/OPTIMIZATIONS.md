# Optimizations — `spel2-recomp`

Catalog of all **general (cross-platform)**, **Android universal (ARM64)**, and **chipset-specific (Mali-G720 / Adreno 650)** optimizations implemented through M6 (`checkpoint/m6-android-boot`).

> [!NOTE]
> All entries below are clean-room descriptions of lifter, HLE runtime, DXVK, shader-container, and build-system changes. No game bytes, HLSL/DXBC blobs, or disassembled instructions are included.

## 1. Measured Performance Progression

### Desktop Linux (`RTX 4070 Mobile`)
| Stage | Scene | FPS | Frame Time | Key Driver |
| --- | --- | ---: | ---: | --- |
| M4 initial bringup | Dwelling / Olmec | `143.9` | `6.95 ms` | Baseline |
| M4 initial bringup | Camp / Volcana / Tide Pool | `~40` | `~25 ms` | Unoptimized lifted FP + D3D11 bridge |
| After `6bd9b1e` + `3ff9d41` | Camp / Volcana | **`143.9`** | **`6.95 ms`** | `RECOMP_FAST_FP`, ThinLTO, lock-free COM unwrap, cached `Map` |

### POCO X8 Pro (`Dimensity 8500-Ultra` / `Mali-G720 MC8`, driver `49.1.0`, Vulkan `1.3.278`, `2756×1268` 120 Hz)
| Stage | Resolution / Preset / Scene | FPS | Frame Time | Profile Notes |
| --- | --- | ---: | ---: | --- |
| Initial M6 boot | Native `2756×1268` / High | `~10.5` | `~95 ms` | Unoptimized ARM64 + `libvkd3d-shader` private LUT spills |
| `44c67fe` + `18f5181` | `1564×720` / Low (Dwelling) | `~55` | `~18.2 ms` | Native-aspect 720p, Mali DXVK overrides, `submits=4.0` |
| `5522200` | `1564×720` / Low (Dwelling) | `~56–60` | `~16.7–18.0 ms` | `RECOMP_FAST_FP=2`, inline `Dispatch`, ARMv8.2, gamepad throttle |
| `16f5e36` | `1564×720` / Low (Dwelling) | **`219`** | **`4.55 ms`** | ICB UBO promotion + flush/refresh tuning (`rt=11 clr=5 submits=2.0`) |
| `16f5e36` | `1564×720` / High (Dwelling/Volcana) | **`132–134`** | **`~7.5 ms`** | Same (`submits=2.0`; locked `120 Hz` with VSync ON) |
| `16f5e36` | Native `2756×1268` / Low | **`120.6`** | **`8.28 ms`** | `rt=16 clr=5 submits=2.4` (before `448e705`) |
| `b18274c` | Native `2756×1268` / High (Volcana) | `48.7–65.7` | `15.2–20.5 ms` | `rt=42 clr=9 disc=0.0 submits=2.5–2.9` |
| `448e705` | Native `2756×1268` / High (Volcana) | `69.8–78.1` | `12.8–14.3 ms` | Flush guard pinned `submits=2.0` (`disc=0.0`) |
| `5d81a87` | Native `2756×1268` / High (Volcana) | **`73–82`** | **`12.2–13.7 ms`** | Auto `DiscardView` (`ONE/ZERO ADD`) active: **`disc=27.0 submits=2.0`** |

### POCO F3 (`Snapdragon 870` / `Adreno 650`, stock driver `512.502.0`, Vulkan `1.1.128`, `2400×1080` 120 Hz)
| Stage | Resolution / Preset | Result | Notes |
| --- | --- | --- | --- |
| Before `b18274c` | Any | `VK_ERROR_DEVICE_LOST` | Mali DXVK overrides active on Adreno 650 |
| `b18274c`–`5d81a87` | `720p` / Native | Renders, purple flicker | Mali `MUTABLE_FORMAT_BIT` drop + auto `DiscardView` active on Adreno |
| **`da3630f`** | `720p` Low | **`121 FPS` (`8.26 ms`)** | `rt=17 clr=5 submits=2.0`, zero flicker |
| **`da3630f`** | Native `2400×1080` Low | **`~90 FPS`** | Clean rendering |
| **`da3630f`** | Native `2400×1080` High | **`~60 FPS`** | Clean rendering |

## 2. General / Cross-Platform Optimizations

### Lifted Codegen & Compiler Pipeline (`patches/swarc/`, `CMakeLists.txt`)
- **Hardware IEEE-754 SSE fast path (`patches/swarc/0009-x86-sse-fast-fp-and-inline-align.patch`, `0012-arm64-lifted-perf.patch`):**
  - `RECOMP_FAST_FP=2` routes SSE scalar/vector FP ops to native IEEE-754 instructions instead of SoftFloat, assumes default MXCSR (`0x1F80`, emitting a one-time warning if `ldmxcsr` changes mode), and compiles `CheckAligned` to a no-op under the fast path.
- **Inlined indirect-call dispatch (`patches/swarc/0012-arm64-lifted-perf.patch`):**
  - `RECOMP_INLINE_DISPATCH=1` exports `g_exe_lo`, `g_exe_size`, and `g_exe_table` so lifted indirect calls/jumps perform a single bounds-checked table lookup inline and fall back to `[[gnu::noinline, gnu::cold]] DispatchSlow`.
- **Non-aliasing guest memory pointer (`patches/swarc/0012-arm64-lifted-perf.patch`):**
  - Marks `uint8_t* __restrict const B = ::recomp::g_guest_base` in `LIFT_ENTER` so Clang keeps guest base and local registers in registers across memory stores.
- **Disable non-call exceptions (`patches/swarc/0012-arm64-lifted-perf.patch`, `CMakeLists.txt`):**
  - `RECOMP_LIFT_NONCALL_EXCEPTIONS=OFF` removes `-fnon-call-exceptions` (needed only for 32-bit SEH faulting frames) from lifted C++ units, freeing instruction scheduling and reducing unwind tables.
- **ThinLTO + `-O3` (`CMakeLists.txt`):**
  - `SPEL2_THIN_LTO=ON` compiles `spel2_lifted` and the runtime executable/library with `-O3 -flto=thin` and links via `ld.lld` (`-fuse-ld=lld -flto=thin -Wl,--thinlto-jobs=4`), enabling cross-TU inlining between lifted functions and HLE helpers.
- **Dispatch trim (`patches/swarc/0002-runtime-dispatch-trim-and-unimpl.patch`):**
  - Removes redundant overhead in `Dispatch` while keeping deterministic `[UNIMPL]` aborts.

### D3D11 Bridge & Input HLE (`src/hle/`)
- **Lock-free COM unwrapping (`src/hle/gfx/d3d11_dxvk.cpp`):**
  - `GuestComHeader` (`static_assert(sizeof == 48)`) embeds the magic tag, native pointer, entry pointer, object ID, and kind directly inside the guest COM allocation so hot `VSSet*`/`PSSet*`/`IASet*`/`OMSet*` calls unwrap without global mutexes or hash-table lookups.
- **Stack-allocated bind arrays (`src/hle/gfx/d3d11_dxvk.cpp`):**
  - `SmallUnwrap<T>` unwraps resource arrays on the stack instead of heap-allocating `std::vector` per bind call.
- **Cached `Map` sizes and inline `shadow0` (`src/hle/gfx/d3d11_dxvk.cpp`):**
  - Stores cached subresource dimensions and an inline `MappedShadow shadow0` entry to avoid repeated `GetDesc` queries and map-table allocations during dynamic buffer uploads.
- **Gamepad hotplug scan throttle (`src/hle/input_sdl3.cpp`):**
  - `RefreshPadsLocked()` throttles SDL gamepad enumeration instead of scanning devices every `XInputGetState` poll.

### Build-Time DXBC Shader Precompilation & ICB Promotion (`src/shaders/`)
- **In-memory `SP2DXBC1` DXBC cache (`src/shaders/precompile_dxbc.cpp`, `src/shaders/dxbc_cache.cpp`):**
  - Precompiles all `14` `mainv_*` (`vs_4_0`) + `93` `mainp_*` (`ps_4_0`) = `107` unique `shaders.hlsl` entry points on the host via `libvkd3d-shader` into `build/shaders/dxbc_cache.bin` (`180,996` bytes on disk, `source_hash=0xad00f8aa5cf5f2d2`), delivering `198/198` startup cache hits and removing runtime `libvkd3d-shader` from Android.
- **Constant `indexable_temp` → Immediate Constant Buffer (`ImmConstBuf`) promotion (`src/shaders/precompile_dxbc.cpp`):**
  - `PromoteConstIndexableTempsToIcb()` detects the 4 constant lookup tables emitted by `libvkd3d-shader` as `DCL_INDEXABLE_TEMP` (`64×vec4` ×2 and `25×vec4` ×2) and rewrites them into SM4 `CustomData` `ImmConstBuf` chunks (opcode `53` / `0x35`, class `3`; `Switch` = `76`). DXVK translates `ImmConstBuf` into read-only UBOs (`m_immConstData`, slot 14) instead of ~1 KB per-pixel `StorageClassPrivate` TLS spills and bounds-check branches.
  - `UpdateDxbcChecksum()` recomputes the modified MD5 checksum at DXBC header bytes `[4..19]` required by DXVK 3.x container validation (`107/107` valid, `0` remaining `DCL_INDEXABLE_TEMP` / `4` ICB shaders).

## 3. Android Universal Optimizations (ARM64, All GPU Vendors)

- **ARMv8.2-A codegen (`CMakeLists.txt`):**
  - Compiles `spel2_lifted`, `spel2`, and SwARc runtime libraries (`recomp_base`, `recomp_log`, `recomp_x86`, `recomp_x87`, `recomp_pe`, `recomp_win32`, `recomp_ucrt`) with `-O3 -march=armv8.2-a+dotprod+rcpc`, plus `-fno-stack-protector` on `spel2_lifted`.
- **39-bit guest VA clamping (`src/hle/memory_39bit.{h,cpp}`, `patches/swarc/0004-win32-x64-va-clamp-and-filemap.patch`):**
  - Clamps high `VirtualAlloc` hints (> 512 GiB ceiling) so `Spel2.exe`'s large reservations fit safely inside Android's 39-bit user VA space.
- **Native-aspect 720p default (`android/app/src/main/java/com/spel2recomp/app/GameActivity.java`):**
  - Computes `--desktop <scaledW>x720` from `Display.getRealMetrics()` preserving phone aspect ratio (e.g., `2756×1268` → `1564×720`) so users get sharp full-width output without defaulting to 3.5 MP across dozens of render targets. In-game settings still expose native resolution.
- **High-refresh-rate display mode & dynamic mode list (`GameActivity.java`, `src/hle/gfx/d3d11_dxvk.cpp`):**
  - `requestMaxRefreshRate()` selects the highest-Hz `Display.Mode` at current physical dimensions via `preferredDisplayModeId`; `AndroidDisplayModes()` reports the real display `refresh_rate`.
- **Windowed DXVK swapchain & locked Android fullscreen (`src/main.cpp`, `d3d11_dxvk.cpp`, `patches/swarc/0013-android-lock-fullscreen.patch`, `src/hle/user32_gaps.cpp`):**
  - Uses windowed DXVK swapchain semantics on Android while locking SwARc's SDL fullscreen state (`UpdateFullscreen`, `SetWindowMode`, `ApplyRect`) and keeping `GetMonitorInfoA` aligned with `--desktop`, preventing mode-switch churn when toggling fullscreen in-game. `GameActivity` handles sticky immersive layout, landscape orientation, and display cutout safe-area mode.
- **Swapchain & VSync configuration (`src/main.cpp` generated `dxvk.conf`):**
  - `dxgi.numBackBuffers = 3`, `dxgi.maxFrameLatency = 2`, `dxgi.tearFree = True`, `dxvk.numCompilerThreads = 2`.
  - `dxgi.syncInterval` is intentionally **omitted** so the in-game VSync toggle controls `FIFO_KHR` (120 Hz locked) when ON and tear-free `MAILBOX_KHR` when OFF.
- **`VK_SUBOPTIMAL_KHR` churn fix (`patches/dxvk/0001-dxvk-native-1.9.2b-mali-android.patch`):**
  - Avoids repeated swapchain recreation on Android compositors that continuously return `VK_SUBOPTIMAL_KHR`.
- **Fragment early-discard tuning (`patches/dxvk/0002-mali-perf-tuning.patch`):**
  - Sets `useSubgroupOpsForEarlyDiscard = false` on Android (`dxbc_options.cpp`).
- **Command-list flush batching (`patches/dxvk/0002-mali-perf-tuning.patch`):**
  - Skips `FlushImplicit(TRUE)` inside `OMSetRenderTargets` and raises `MinFlushIntervalUs = 33000` / `IncFlushIntervalUs = 8000` in `d3d11_context_imm.cpp`, pinning `vkQueueSubmit` calls to **`submits=2.0`** per frame.
- **Package-update-aware shader cache extraction (`GameActivity.java`):**
  - Re-extracts `assets/dxbc_cache.bin` when missing, size-mismatched, or older than `PackageInfo.lastUpdateTime`, ensuring APK upgrades always deploy rebuilt shader optimizations.
- **Queue submit instrumentation (`patches/dxvk/0002-mali-perf-tuning.patch`):**
  - Exports `dxvk_android_get_queue_submit_count()` from `dxvk_cmdlist.cpp` so `[profile]` reports `submits=`.

## 4. Chipset-Specific Optimizations & Multi-GPU Guardrails

All Arm Mali–specific workarounds are strictly gated on Vulkan `vendorID == 0x13B5u` so non-Mali GPUs (such as Qualcomm Adreno) retain conformant DXVK behavior.

### Arm Mali-G720 MC8 (`vendorID = 0x13B5`)
- **AFBC preservation (`patches/dxvk/0002-mali-perf-tuning.patch`, `d3d11_texture.cpp`):**
  - Drops `VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT` on concrete (non-typeless), non-UAV, single-sample, non-backbuffer D3D11 textures so Mali AFBC compression remains active on `R8G8B8A8_UNORM`/`SRGB` render targets. Preserves `DXGI_USAGE_BACK_BUFFER` mutability because Spelunky 2 binds an SRGB RTV to the UNORM backbuffer.
- **Automatic `DiscardView` on full-screen overwrites (`src/hle/gfx/d3d11_dxvk.cpp`):**
  - When `AutoDiscardEnabled()` is true (Android default only when `g_gpu_vendor_id == 0x13B5u`; overridable via `SPEL2_AUTO_DISCARD=0/1`), emits `ID3D11DeviceContext1::DiscardView` (`VK_ATTACHMENT_LOAD_OP_DONT_CARE` / `VK_IMAGE_LAYOUT_UNDEFINED`) before provably full-screen NDC opaque overwrite quads.
  - Recognizes both `BlendEnable=FALSE` and `BlendEnable=TRUE` with `ONE/ZERO ADD` (RGB & Alpha, `WriteMask=0xF`, `!AlphaToCoverage`), allows full-RT scissor rects, skips redundant discards after clears, and verifies exact quad vertex/index coverage (`count == 6`, `__builtin_popcount == 3`). Measured **`disc=27.0`** on Volcana High native `2756×1268` (tile-memory load bandwidth eliminated).
- **Driver/shader flags (`patches/dxvk/0002-mali-perf-tuning.patch`):**
  - `robustBufferAccess = VK_FALSE` (`d3d11_device.cpp`).
  - `shaderDemoteToHelperInvocation = VK_FALSE` (`d3d11_device.cpp`).
  - `dxvk.useRawSsbo = True` (`dxbc_options.cpp`, reverted to `Auto` on non-Mali).
  - `d3d11.relaxedBarriers = True`, `d3d11.ignoreGraphicsBarriers = True` (kept isolated in `dxvk.conf`, not baked into C++), `d3d11.floatControls = False`, `d3d11.invariantPosition = False` (`d3d11_options.cpp`).
- **Mali Vulkan 1.1 compatibility (`patches/dxvk/0001-dxvk-native-1.9.2b-mali-android.patch`):**
  - Specialization-constant bool-vector workaround (prevents unbound-texture select miscompilation returning black textures), optional Vulkan 1.1 feature probing, ARM64 `yield`/`__builtin_ctz` guards, and bad mip/layer view range guard (upstream ref: `brayan6264/dxvk-mali-android`).

### Qualcomm Adreno 650 (`vendorID = 0x5143`, stock driver `512.502.0`)
- **Strict Mali vendor-gating (`b18274c`, `da3630f`):**
  - On `vendorID != 0x13B5u`, `d3d11_options.cpp` resets `relaxedBarriers=false`, `ignoreGraphicsBarriers=false`, `floatControls=true`, `invariantPosition=true`; `dxbc_options.cpp` reverts `useRawSsbo=True` to `Auto`; `d3d11_device.cpp` keeps supported `robustBufferAccess` and `shaderDemoteToHelperInvocation` — fixing `VK_ERROR_DEVICE_LOST`.
  - `d3d11_texture.cpp` retains `VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT` and `d3d11_dxvk.cpp` disables default auto `DiscardView` (`RecordGpuVendor(dev)`) — fixing UBWC/layout purple-block flickering on Adreno 650.

## 5. Runtime Environment & Diagnostic Toggles

| Variable | Effect |
| --- | --- |
| `SPEL2_PROFILE` | `1` logs 1-second averages (`fps`, `frame`, `sim`, `d3d_bridge`, `map`, `present`, `draws`, `rt`, `clr`, `disc`, `submits`). |
| `SPEL2_AUTO_DISCARD` | `0`/`1` overrides vendor-gated auto `ID3D11DeviceContext1::DiscardView` default. |
| `SPEL2_DXBC_CACHE` | Path to precompiled `SP2DXBC1` `dxbc_cache.bin`. |
| `SPEL2_NO_RUNTIME_D3DCOMPILER` | `1` forbids runtime `libvkd3d-shader` fallback (always `ON` on Android via `SPEL2_DISABLE_RUNTIME_D3DCOMPILER`). |
| `SPEL2_VERBOSE_SHADERS` | Enables per-shader `[d3dcompiler]` startup logs. |
| `SPEL2_DESKTOP` | Overrides reported desktop resolution (`WxH`). |
| `SPEL2_MAX_FRAMES` | Exits cleanly after `N` presented frames (used by headless smoke/parity checks). |
| `SPEL2_DUMP_FRAME_BMP` | Dumps the target frame's backbuffer to a BMP file for pixel-exact parity diffs. |
| `SPEL2_D3D11_MANIFEST` / `SPEL2_D3D11_MANIFEST_FRAME` | Writes a JSON D3D11 call/state manifest for the selected frame. |
| `SPEL2_FORCE_AUDIO` | Overrides muted or zero-volume FMOD buses for debugging. |
| `SPEL2_SINGLE_PAD` | `1` caps XInput enumeration to slot 0 (duplicate-player guard). |
| `SPEL2_VSYNC` | `auto` / `on` (`1`) / `off` (`0`) overrides `IDXGISwapChain::Present` `SyncInterval` live (also exposed in native Android settings). |
| `SPEL2_DEADZONE` | `0`–`50` sets radial controller stick deadzone percentage with smooth rescaling (also live via JNI). |
| `DXVK_CONFIG_FILE` | Path to `dxvk.conf` (auto-generated on Android under `<data-dir>/spel2/dxvk.conf` if unset). |
