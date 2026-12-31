# mali-g31

Arm Mali-G31 (Bifrost) hardware-3D WDDM miniport for the Vontar X3 (Amlogic S905X3, `gpu@ffe40000`), developed
outside the LiberNT tree. It is a `softgpu_engine` platform provider with `SOFTGPU_PLATFORM_HARDWARE_3D`, modelled on
`drivers/directx/rpi3vc4`. Display is the UEFI GOP framebuffer handed over by dxgkrnl.

## State

Verified on the Vontar X3: the driver loads, powers the GPU domain, reads `GPU_ID 0x70930000` (one shader core,
three job slots) and starts the adapter (`MALI-G31: GPU_ID ... shaders 0x1 slots 0x7` in the kernel log), and a host-side
check of the page-table builder. No job has been submitted yet: there is no user-mode driver (see below), so
rendering still falls back to software.

The driver also runs on the Vontar X4 (Amlogic S905X4, `gpu@fe400000`), see `tools/tvbox/boards/s905x4/PORTING.md`.

SoC bring-up facts of the X3 (found by diffing SoC registers against a working Android):
- Power domain: `AO_RTI_GEN_PWR_SLEEP0`/`ISO0` bit 18 and `HHI_MEM_PD_REG0` bits 29:26 are off after boot; lift the sleep bit,
  power the memories, assert the resets, drop the isolation, release the resets (meson-ee-pwrc order).
- Clock: `HHI_MALI_CLK_CNTL` has two glitch-free branches; the switch completes only while the branch being left is clocked,
  so the gated-off branch 0 at power-up must be programmed in place (start point 285.7 MHz, the vendor's `dvfs285_cfg`).
- The G31 has a 33-bit GPU VA space (`MMU_FEATURES 0x2821`), so `MALI_GPU_VA_BITS` is 33.
- Never read AO registers beyond the power block (0x0E0-0x0FC): `AO+0x70` and others reset the SoC.

Implemented:
- `mali_hw.c`: soft reset, GPU info readout, L2/tiler/shader power, interrupt latching, AS programming, job slot start/stop.
- `mali_pgt.c`: kernel-built AArch64-4K page table (39-bit VA) per job slot, from a fixed contiguous pool.
- `mali_jobmap.c`: keeps that table between jobs and rewrites only the mappings that differ from the last job of the slot.
- `platform_mali.c`: Render validation (allocation/slab bounds, overlaps, page budget, job chain mapped, write flags),
  ring of 16 submissions, concurrent execution across job slots, ISR + DPC fence retirement, 100 ms watchdog with 5 s job timeout,
  fault notification (`DXGK_INTERRUPT_DMA_FAULTED`), GPU reset through a work item, ordered NOP entries, private escape.
- `mali_abi.h`: UMD <-> miniport contract (`MALI_SUBMIT`, `MALI_ESCAPE_INFO`).

Not done (needed for Linux panfrost parity):
- A user-mode driver. Nothing produces `MALI_SUBMIT` yet: Mesa panfrost, its shader compiler and a d3dkmt winsys must be
  ported. `softgpuum.dll` is registered as the UMD meanwhile, so rendering falls back to software.
- Per-slot address space and page table (AS n for slot n): jobs on different slots run concurrently, retired in fence order. Each job gets its own page table built from the allocations in its Render list (up to 128), so a process reaches only what it submits; there is no persistent per-process VM as in Linux, and no job chain dependencies.
- Power management, devfreq, performance counters, protected mode.

## INFO_NEEDED

- Clock, resets and regulator for the GPU on S905X3: implemented in `MaliSocPowerUp`/`MaliSocSetClock` from the DTS and the Linux clk-g12a / reset-meson sources (studied, not copied) and cross-checked against them (HHI base, `MALI_CLK_CNTL` 0x1B0 fields, parent order, reset ids 20/78 and the 0x7C level offset, IRQs 160-162, all seven OPPs 125-800 MHz). Never run on the device. Still unknown: whether the SoC leaves the fixed PLL running (the driver only sets the fclk gate bits in `HHI_FIX_PLL_CNTL1`).
- Mapping of the three line interrupts (job/mmu/gpu) by dxgkrnl for an FDT PDO; the ISR reads all three status registers.
- `JS_CONFIG` flush-id/`JOB_CHAIN_FLAG` and `START_MMU` are skipped as they apply to other GPU variants.
- `JS_STATUS` exception codes are not decoded; any error/MMU/GPU fault bit faults the fence.

## Build (arm64)

```sh
cd LiberNT/output-Clang-arm64-debug
cmake -DVONTAR_X3_SUPPORT=ON .
CCACHE_DISABLE=1 ninja mali_g31
```

The driver lives in `drivers/directx/mali-g31`, added by `drivers/directx/CMakeLists.txt` under
`LIBERNT_USE_WDDM AND WDDM level >= 2000 AND ARCH arm64 AND VONTAR_X3_SUPPORT`. Host tests (from this directory):

```sh
cc -std=c11 -Wall -Itests/host -I. -o /tmp/pgt_test tests/host/pgt_test.c mali_pgt.c
cc -std=c11 -Wall -Wextra -Itests/host -I. -o /tmp/jobmap_test tests/host/jobmap_test.c mali_jobmap.c mali_pgt.c
cc -std=c11 -Wall -Wextra -o /tmp/va_test tests/host/va_test.c
cc -std=c11 -Wall -Wextra -o /tmp/pending_test tests/host/pending_test.c
cc -std=c11 -Wall -Wextra -I. -o /tmp/sched_test tests/host/sched_test.c
cc -std=c11 -Wall -Wextra -I. -o /tmp/cache_test tests/host/cache_test.c
```

`kmod_wait_test` runs the real `pan_d3dkmt_kmod.c` of the Mesa submodule against a model GPU (bash):

```sh
M=../../../submodules/mesa/src
cc -std=gnu11 -Wall -Wno-unused-function -DHAVE_PTHREAD -DHAVE_STRUCT_TIMESPEC -DHAVE_TIMESPEC_GET \
   -Itests/host/kmod_wait -I$M/gallium/winsys/panfrost/d3dkmt -Iumd -I. -I$M/../include -I$M -I$M/panfrost/lib \
   -I$M/panfrost/lib/kmod -I$M/panfrost -I$M/panfrost/genxml -I$M/panfrost/model -I$M/gallium/include \
   -idirafter $M/../cmake/panfrost/compat -o /tmp/kmod_wait_test tests/host/kmod_wait_test.c tests/host/kmod_wait/stubs.c \
   $M/util/{ralloc,sparse_array,u_dynarray,os_time,blob,hash_table,simple_mtx,log,os_misc,u_call_once,rand_xor}.c \
   $M/c11/impl/{threads_posix,time}.c $M/panfrost/lib/kmod/pan_kmod.c
```

`umd/pan_d3dkmt_{kmod.c,kmod.h,va.h,pending.h}` are mirrored in
`submodules/mesa/src/gallium/winsys/panfrost/d3dkmt/` (the Mesa submodule is a separate repository); keep the copies identical.

## Still to do for the tree

Add a kernel-mode test for `MaliPgt*` and Render validation.

## Hardware facts from Armbian (panfrost, kernel 6.18, vontar-armbian)

- GPU_ID 0x7093 (Mali-G31), shader_present 0x1, l2_present 0x1, AS_PRESENT 0xff, JS_PRESENT 0x7, MMU_FEATURES 0x2821.
- IRQs: job SPI 0xa2, mmu SPI 0xa1, gpu SPI 0xa0 (matches the DTS).
- DT: clocks = <&clkc 0xaf>, resets = <&reset 0x14>, <&reset 0x4e>, mali-supply phandle 0x3c. Initial clock 24 MHz, OPPs 125-800 MHz.
- Register dump on hardware (panfrost loaded): GPU_ID 0x70930000, L2_FEATURES 0x07100206, TILER_FEATURES 0x209, MEM_FEATURES 1, MMU_FEATURES 0x2821, AS_PRESENT 0xFF, JS_PRESENT 7, SHADER_PRESENT 1, TILER_PRESENT 1, L2_PRESENT 1, STACK_PRESENT 0. These match mali_regs.h and the presence checks in MaliHwStart.
- Clock: the GPU gate `mali` is a deviceless-parent mux chain (mali_1_sel 500 MHz -> mali_1_div -> 125 MHz), enabled by panfrost. The bootloader leaves mali_0 at 24 MHz and does not enable the gate, so the driver must enable the clock itself.
- Regulator: fixed `mali` 800 mV, enabled by panfrost (its parent AO_5V is on).
- SoC power-up (`MaliSocPowerUp` in `mali_hw.c`), derived from the DTS and the Linux clk-g12a / reset-meson sources, never tested on the device:
  - HHI at 0xFF63C000, MALI_CLK_CNTL at +0x1B0: mux bit 31, branch 0 = sel[11:9] div[6:0] gate bit 8, branch 1 = sel[27:25] div[22:16] gate bit 24. The idle branch is set to fclk_div4 / 4 = 125 MHz, gated on, then the mux is flipped.
  - Resets (axg, active low, level offset 0x7C from 0xFFD01004): ids 20 and 78 are bits 20 of 0xFFD01080 and 14 of 0xFFD01088, released by setting the bit.
  - Regulator `mali` is `regulator-always-on` with no GPIO: nothing to do.
- The fclk_div* gate for the chosen parent (`HHI_FIX_PLL_CNTL1` 0x2A4, bits 25/20/21/22/23 for div2p5/3/4/5/7) is set before each clock switch; the fixed PLL itself is assumed locked by the firmware.

## Frequency scaling

The seven OPPs of the DTS (125, 250, 285.7, 400, 500, 666.7, 800 MHz) are derived from fclk_div2p5/3/4/5/7 with a divider, all at the fixed 800 mV `mali` regulator, so only the clock changes. `MaliHwSetLevel` switches the glitch-free mux. The 100 ms watchdog runs a utilization governor (`mali_gov.h`, host test `gov_test`): busy time is accounted exactly per window, 45% or more jumps to 800 MHz, otherwise the lowest OPP keeping about 40% utilization is chosen. After 30 idle ticks (3 s) the shader, tiler and L2 domains are powered off; the next submission powers them back on (a failure triggers a reset). Power gating is untested on hardware. The sources are the DTS and clk-g12a; this is untested on hardware.

## User-mode driver (umd/)

`umd/malikmt.c` is the D3DKMT layer that a Mesa panfrost winsys sits on, written against `mali_abi.h` and the softgpu allocation contract. It builds on arm64 as `libmalikmt.a` and has not been run on hardware.

- `malikmt_open` opens the adapter and device, queries `MALI_ESCAPE_INFO`, requires the `HARDWARE_READY | JOB_SUBMIT | PER_SUBMIT_MMU` caps and creates a context plus a device sync buffer.
- `malikmt_bo_*` creates, locks, unlocks and destroys linear buffers, using a softgpu DXVA compressed-buffer allocation record as plain bytes.
- `malikmt_submit` places the windows (GPU VA, buffer, offset, size, flags) and the job chain into a `MALI_SUBMIT` in the context command buffer and calls `D3DKMTRender`. The sync buffer is always allocation 0, so a job fences against it; an optional fence buffer joins the allocation list too.
- `malikmt_wait_idle` locks and unlocks the sync buffer, which waits for all earlier submissions in WDDM.
- Per-job fences: the Mesa backend keeps 16 fence buffers and puts `fences[seq % 16]` into each submission's allocation list; `malikmt_bo_wait` locks it (with `DonotWait` for a poll), which waits for the submissions that use it. A slot is reused every 16 jobs, so a wait can cover later jobs on the same slot. `panfrost_fence_finish` and `panfrost_fence_create` use these sequence numbers (`wait_seq` kmod op) instead of DRM syncobjs.
- Buffer sharing: BOs allocated without an exclusive VM get a dedicated shared D3DKMT resource (`malikmt_bo_create_shared`); `pan_kmod_bo_export` returns its global share handle in place of a dma-buf FD, and `pan_kmod_bo_import` opens one in another process (`malikmt_bo_open_shared`) into its own GPU VA window. The miniport only validates open-allocation calls; it keeps no per-open state.

`malikmt.h` is plain C (no Windows headers) so a Mesa translation unit can include it; the D3DKMT types stay inside `malikmt.c`. The miniport reports the extra capability words Mesa needs (texture features, workgroup and barrier limits, AFBC features) in `MALI_ESCAPE_INFO` ABI version 2.

### pan_kmod backend (`umd/pan_d3dkmt_kmod.[ch]`)

Implements Mesa's OS-neutral `pan_kmod_ops` on top of `malikmt`. It is not part of the CMake build because it needs Mesa headers; it syntax-checks cleanly against the vendored Mesa headers with stubs for `xf86drm.h` and `util/os_mman.h`.

- BOs are sub-allocated from 8 MiB arenas (1 MiB and larger get a dedicated arena); one arena is one D3DKMT allocation and one GPU VA window, so a batch maps at most `MALIKMT_MAX_MAPPINGS` (32) arenas and fails with `-E2BIG` beyond that.
- GPU VA is assigned in user space from a first-fit allocator: 16 MiB to 4 GiB for everything, executable arenas stay below 4 GiB and no arena crosses the 4 GiB line.
- `pan_d3dkmt_kmod_submit` maps the arenas of the listed BO handles and runs a job chain (slot 0 for fragment jobs, slot 1 otherwise).
- Not advertised: alloc-on-fault heaps, coherency, GPU timestamps, sparse maps, dma-buf, perf counters.

## Still missing for a working accelerated desktop (none of it exists yet)

1. Done and compile-verified (arm64, mingw): GDI presentation (`panfrost_d3dkmt_present`: map + `SetDIBitsToDevice`, CPU copy, not zero-copy), Mesa patches for a DRM-free panfrost (optional `bo_mmap`/`bo_munmap`/`jm_submit`/`wait_idle` kmod ops, `panfrost_create_screen_kmod`, compat headers in `cmake/panfrost/compat`, stubs for absent architectures in `cmake/panfrost/pan_arch_stubs.c`). Per-job fences and import/export by share handle are in (compile-verified only). Still open: renderonly scanout, and the Gallium winsys-handle types other than FD are not mapped to share handles.
2. Done and compile-verified: `-DENABLE_MESA_PANFROST=ON` (with `-DVONTAR_X3_SUPPORT=ON`) builds panfrost v6/v7 into `mesa_gallium.dll` on arm64; `MESA_PANFROST` defaults to OFF in the Mesa feed. The link succeeds; nothing has been executed. D3D10 UMD (`malid3d.dll`, target `malid3d` in `PanfrostTargets.cmake`, source `targets/d3d10umd/d3d10_panfrost.c`) is written and compile/link-verified only. It reuses the vendor-neutral `frontends/d3d10umd`, `malikmt_open_umd` (legacy `D3DDDI_DEVICECALLBACKS`, the set `d3dumdrt` provides at allocation-info v1; read from code, not observed), a runtime-resource window in `pan_d3dkmt_kmod` and a panfrost identity rotation for display targets. Display-target/scanout resources are forced linear with a 64-byte pitch and a surface description for softgpu, and creation fails if panfrost's stride differs. The BO cache is disabled for this screen. Registration: `mali_g31_reg.inf` lists `malid3d.dll` for D3D10/11; `-DENABLE_MESA_PANFROST=ON` stages it. Shared resources (`MISC_SHARED`) are supported for single-layer, non-compressed, non-depth 2D textures, with or without mip levels: they are forced linear with a 64-byte pitch, and the creator writes a versioned resource-level private blob (`malikmt_resource_parse`: BO size plus the description in `d3d10_panfrost.c`) that `OpenResource` in another process reads back and imports through the pending-open window; the opened BO adopts the allocation the runtime opened. Compile-verified only; whether dxgkrnl and `d3dumdrt` hand the blob and `CreateShared` through as assumed is unobserved. Known gaps: other shared resource shapes (buffers, arrays) are refused, rotation is refused for back buffers bound as shader resources (sampler descriptors embed the GPU address), one resource creation at a time per device, the claimed 10.0 level is not met: Panfrost has no geometry shaders, and the DDI has no level below 10.0, so `CreateGeometryShader` reports `DXGI_DDI_ERR_UNSUPPORTED`, `GsSetShader` no longer calls missing pipe hooks and draws with a real GS bound are skipped (stream output without a GS goes through the vertex-shader variant; untested); per-submit page-table accounting is exact and a job may map up to 128 allocations (page-table pool 256 pages per slot), isolation is per submission, so the Linux per-VM address space is not needed, the pending-resource window (including the shared blob slot) has a host test (`tests/host/pending_test.c`, no GPU or Mesa needed) but the kmod integration around it does not; `UserModeDriverNameWow` deliberately stays `softgpuum.dll` (32-bit apps use the software path, as with `k1xdpu`; Mesa Gallium is not built for x86 either); the driver is arm64-only (`drivers/directx/CMakeLists.txt` guards it with `ARCH arm64`), so amd64/i386 trees never build it and no such build was run. The host tests also pass as x86_64 binaries. Repeated imports of one share handle now reuse a single arena (reference-counted; no host test, compile-verified only), and the kmod got more state asserts (kernel side: IRQL asserts in `MaliHwInterrupt`, register-access asserts in reset/power). Nothing has run on hardware or in a VM. `libpan` was generated locally on macOS with a meson build of the Mesa feed (Homebrew LLVM 23, `spirv-llvm-translator`, `spirv-tools`; `-Dgallium-drivers=panfrost -Dmesa-clc=enabled -Dprecomp-compiler=enabled`); the outputs for arch 6 and 7 are checked in under `submodules/mesa/cmake/panfrost/precomp/`. `panfrost_compile` needed throw-away drm/eventfd/timerfd stubs on macOS.
   `libpan` (OpenCL kernels for `pan_precomp.c`) was generated locally on macOS with a meson build of the Mesa feed (Homebrew LLVM 23, `spirv-llvm-translator`, `spirv-tools`; `-Dgallium-drivers=panfrost -Dmesa-clc=enabled -Dprecomp-compiler=enabled`, targets `src/panfrost/libpan/libpan_shaders_v{6,7}.c` and `libpan_v{6,7}.cpp`). `panfrost_compile` links the Linux kmod libraries, so the build needs throw-away stubs for `xf86drm.h`, `sys/eventfd.h`, `sys/timerfd.h` and a stub archive for the `drm*` calls. The outputs for arch 6 and 7 are checked in under `submodules/mesa/cmake/panfrost/precomp/`; they have not been compiled for Windows yet.
3. Per-submit completion that does not need a CPU wait, and TLS-alloc/timestamp registers in the miniport.
4. Booting LiberNT on the box and checking each layer: interrupt delivery, the clock/reset bring-up, cache behaviour of the CPU mapping versus the GPU's non-cacheable attributes, and the persistent CPU lock of arena allocations during `D3DKMTRender`. The Armbian box is production and cannot be used for this.

## Host tests

`tests/host/pgt_test.c` checks the page-table builder against a shim `ntddk.h`:
`cc -std=c11 -Wall -Itests/host -I. -o /tmp/pgt_test tests/host/pgt_test.c mali_pgt.c && /tmp/pgt_test`

`tests/host/va_test.c` checks the GPU VA range set and page-run search from `umd/pan_d3dkmt_va.h` (shared with the Mesa backend; keep the winsys copy identical):
`cc -std=c11 -Wall -Wextra -o /tmp/va_test tests/host/va_test.c && /tmp/va_test`

## Without-hardware audit

- `pan_d3dkmt_kmod_wait_seq` honours finite timeouts (compile-only, untested).
- Kernel-mode test `MaliPgt` (kmtests) covers `MaliPgt*`; it is built, never run.
- D3D10 caps: 8 render targets and 16K textures are within panfrost limits. Only geometry shaders are missing, so level 10.0 is not met.
- Shared mips, buffers and arrays are blocked by panfrost import limits.
- amd64/i386 are unaffected by inspection and were never built.
- Not done, needs hardware or undocumented registers: DVFS, power management, cache attributes, perf counters (`INFO_NEEDED`), dma-buf/renderonly, zero-copy present, display/HDMI, explicit fence dependencies.

## Perf counters

Escape ABI v4 (`MALI_ESCAPE_OP_PERF`, `MALI_CAP_PERFCNT`) and `malikmt_perf_start/dump/stop` give one counter session per adapter; `malikmt_perf_start_masked` selects the job manager, shader, tiler and L2 enable masks (default: all). The session is owned by the KMD device (one per process), and `SoftGpuPlatformDestroyDevice` stops it when the owner's device is destroyed. The dump buffer is non-cached contiguous memory mapped through its own address space (`MALI_PERF_AS`, 3); the dump size follows the block layout in `mali_perf.h` (host test `perf_test`). A dump issues the sample command, then a cache clean, and waits for both events (1 s timeout). dxgkrnl connects only the first interrupt line (job), so the dump polls the GPU event register every millisecond (host test `mali-g31.perf_dump`). A GPU reset or a timeout kills the session until stop and start. The session holds the cores powered.

Mesa: `pan_d3dkmt_kmod.c` implements `perf_create/enable/disable/dump/destroy` for Mesa's `pan_kmod` perf sessions. It samples on each dump (no thread), patches the block timestamps with the CPU monotonic clock in nanoseconds and consolidates like the Linux backend. Compile-verified only; untested on hardware.

## Cache attributes

GPU mappings use AttrIndx 1 (write-back, inner-shareable) as the Linux driver does; index 0 stays non-cacheable. CPU mappings remain write combined and jobs clean/invalidate at their boundaries. Unverified on hardware.

## Known limits (software)

- Explicit fences/syncobj: cross-context ordering is provided by the WDDM scheduler.

## Direct3D 9 (skeleton)

`malid3d9.dll` (Mesa nested build, target `malid3d9`, not installed and not referenced by the INF) links `softgpuum.c`
with a Gallium backend (`frontends/d3d9umd/d3d9_backend.c`). It creates a Panfrost screen and pipe context per
device through `SoftGpuUmGetRuntime`. Caps still fall through to the linear 2D path and no 3D entry is overridden yet,
so there is no D3D9 acceleration. Compile-only; nothing has run on hardware.

Also present: an SM1.x-3.0 bytecode decoder (`d3d9_sm.c`, host-tested) and a TGSI translator (`d3d9_tgsi.c`), plus
shader create/set/delete and shader constant entries (`d3d9_shaders.c`) installed by the backend. A single ps_2_0
sample was translated on the host; nothing else was run.

`d3d9_state.c` adds render/sampler state to blend/depth-stencil/rasterizer/sampler CSOs, viewport/scissor/z-range,
render target and depth binding, vertex declarations, stream and index binding (including user pointers), the
DrawPrimitive/DrawIndexedPrimitive(2) variants and Clear. It compiles only and has never run. It expects resource
handles to be `struct d3d9_resource` wrappers created by `d3d9_resource.c` (buffers, 2D/cube/volume textures with
mips, lock/unlock, Blt, ColorFill, DepthFill, mip generation, Present via a copy into the softgpuum surface, Flush).
`d3d9_caps.c` reports a static D3DCAPS9 (SM3.0 claimed), a fixed format table and zero queries; formats are not
probed from the screen because adapter-level GetCaps has no screen. All of this compiles only and has never run.
`d3d9_ff.c`/`d3d9_ff_gen.c` emulate the fixed-function pipeline when a draw has no user VS/PS: SM3 bytecode is generated
per state key (cached) and goes through the normal translator. Covered: WVP or XYZRHW transform, vertex lighting
(up to 8 point/spot/directional lights, material colour sources, local viewer, specular), vertex/table/range fog,
up to 8 texture stages with all D3DTOP combiners (PREMODULATE is treated as MODULATE; bump-env-map perturbs the next stage coordinates, projected stages after a bump get an approximate offset), RESULTARG/CONSTANT/TFACTOR,
texcoord generation (camera-space normal/position/reflection, sphere map), texture transforms and projection. The generated
bytecode decodes on the host (`tests/d3d9_ff_gen_test.c`); the maths and the DDI glue have never run.
`d3d9_query.c` maps event and occlusion queries to pipe queries (non-blocking GetQueryData); stream frequency dividers drive instancing. Both are compile-only.
Alpha test is passed through the DSA state (panfrost cmdstream reads alpha_func and alpha_ref_value); untested.
User clip planes (up to 6) are emulated because panfrost reports no clip-plane support: the translator builds a shader variant with plane distances written as extra varyings by the VS (planes sit in constant slots 288-293; fixed-function planes are transformed by the inverse view-projection) and KILL_IF in the PS; shaders with subroutines or an explicit main `ret` skip clipping. Compile-only.
Range fog with table fog is per pixel (the VS passes the view position, the PS takes its length). Timestamp, disjoint and
frequency queries exist: TIMESTAMP uses `PIPE_QUERY_TIMESTAMP` when the screen reports it (the kmod does not yet: GPU
timestamp source is a TODO) and otherwise falls back to a CPU QueryPerformanceCounter taken when the GPU-finished
query is first seen, which is only an approximation. Vertex textures use sampler stages 257-260 (slots 16-19, bound to the
vertex stage; `texldl` in vs_3_0). Multisampling is 4x only (Panfrost on this GPU reports no 2x): render targets and
depth buffers with `nr_samples`, rasterizer multisample, sample mask, resolve through `pipe->blit` in Blt; MS surfaces
cannot be locked, sampled or presented. All compile-only.
Zero-copy Present and shared resources: 2D single-level non-MS colour resources that are Primary, A8R8G8B8/X8R8G8B8 render targets or shared are created through the runtime-resource window (`panfrost_d3dkmt_runtime_resource_begin/end`, linear, 64-byte pitch, surface description for presentable ones), so the Mali BO is the runtime's allocation. Present then calls `pfnPresentCb` directly with that allocation and the present context (no softgpuum shadow surface, no copy); other resources keep the copy path. Shared resources carry a versioned blob (`d3d9_shared_blob`) and `pfnOpenResource` rebuilds the pipe resource through `resource_from_handle`. Only Blt/Flip with interval IMMEDIATE are handled, there is no identity rotation for flip chains, and shared mips/cubes/volumes/depth/MS are rejected. Compile-only; the allocation private data, runtime handle semantics (`hResource` as the runtime handle on create/open) and kernel present of these allocations are assumptions never run on hardware.
Caps advertise more fixed-function features than are implemented.

## First rendering on hardware

On the Vontar X3, `d3d10probe` clears a 64x64 RGBA8 render target through `malid3d.dll` (Mesa panfrost) and `mali_g31.sys`, copies it to a staging texture and reads back `ff 80 40 ff`; the tiler and fragment jobs run on the GPU and the kernel log shows no job errors or TDR. What it took:

- The S905X3 needs the Amlogic power override (`GPU_PWR_KEY` unlock, then `GPU_PWR_OVERRIDE1 = 0x200fff`) after the soft reset; without it the L2 flush and the address-space commands never complete.
- CPU caches are cleaned over the mapped regions before a job starts.
- Ring entries start strictly in order, because the fragment job consumes the tiler output (`mali_sched.h`, `tests/host/sched_test.c`).
- `SoftGpuPlatformResetFromTimeout` empties the ring and soft-resets the GPU before dxgkrnl reuses the jobs' memory. dxgkrnl gives up on a job after 2 s, the driver's own watchdog only after 5 s (`submodules/host-tests/mali-g31/t_timeout_reset.c`).
- All slots use address space 0.
- The UMD returns the pages of a freed BO to the arena after the last job that uses them, without waiting for it, and `bo_map_lock` of the panfrost device is initialised.

Only this one scene was run. Idle power gating after 3 s stayed enabled in this run.
