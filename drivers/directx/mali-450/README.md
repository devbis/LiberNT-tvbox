# Mali-450 MP (Utgard) WDDM miniport

Target: Rockchip RK3318/RK3328 TV boxes (Mali-450). Separate from `mali-g31`: Utgard (GP/PP/L2, per-block MMU) is a
different architecture from Bifrost, so no job-manager or page-table code is shared.

## Status
Compile-verified and host-tested only for the miniport and user mode. Nothing of them has run on hardware or in a VM.

Measured on the H96 Max V11 with `probe/m450probe.sys` (log-only; `sc start`, read `C:\lastboot.log`):
- Mali-450 MP2 is powered and clocked as left by U-Boot: GRF bus-idle request 0, `aclk_gpu` gates open, `SRST_GPU_A`
  deasserted, `CRU_CLKSEL_CON44` 0x42.
- GP version 0x0d070000, PP0 and PP1 version 0xcf070000, L2 at 0x1000 size 0x07100206 and at 0x10000 size 0x070d0206.
- GP, PP, GP-MMU and both PP-MMUs are idle with paging off (MMU status 0x80000018). GP INT_RAWSTAT has RESET_DONE set.
- The power controller is in the GRF at 0xff100000 (req 0x414, idle/ack 0x484), not in a separate PMU. A read at
  0xff140000 hangs the CPU.
- `probe/m450selftest.sys` runs a real GP (PLBU only) + PP (clear) job through `mali450_hw.c` and `mali450_pgt.c` with the
  MMUs enabled (polling, no interrupt line), command streams from Mesa's lima packers (`probe/gen/gen_clear_job.c`,
  `probe/selftest_data.h`). A 64x64 B8G8R8A8 frame cleared to (0.2, 0.6, 0.8, 1.0) reads back as 4096 of 4096 pixels
  0xff3399cc, 3 runs of 3. `sc create m450st type= kernel binPath= ...`, `reg add ...\Services\m450st /v Stage /t REG_DWORD /d N`
  (1: start/reset, 2: + GP job, 3: + PP job), then `sc start m450st` and read `C:\Windows\m450test.log` (flushed per line).
- Found by it: `M450HwStart` failed with 0xc00000a3 when the previous owner left paging enabled (the DTE probe write is ignored);
  the MMUs are now hard-reset before the probe and in `M450HwStop`.
- The 7 interrupt lines (translated vectors 122 gp, 119 gpmmu, 125 pp, 120 pp0, 121 ppmmu0, 123 pp1, 124 ppmmu1) are in the
  device's resource list; dxgkrnl connects only the first, `mali_450` connects the other six to the same handler. Verified:
  both a GP and a PP job finish through interrupts.
- Render-only: the adapter starts with `sources=0` next to `rk3328display`; `m450kmt_open` finds it with
  `D3DKMTEnumAdapters2`. `probe`-free path: `m450kmttest.exe` runs the clear job through D3DKMT, dxgkrnl and the miniport (PASS).
- Reading the Mali PMU block (0x2000..) never completes and hangs the CPU: do not touch it (this driver does not).

- `mali_450.sys` builds over the common softgpu KMDOD core with `HARDWARE_3D`, private escape and device context.
- `mali450_regs.h`: Utgard offsets and bits written from studied public descriptions (not copied). All unverified.
- `mali450_hw.c`: CRU clock ungate and `SRST_GPU_A` deassert, version probe, MMU probe, L2 init, GP and PP soft reset,
  MMU enable per job (hard reset then DTE and paging), GP and PP job start, interrupt latching, raw polling fallback.
- `mali450_pgt.c`: two-level 32-bit page table (1024 PDEs, 1024 PTEs, 4 KiB pages, uncached PTE flags), built per job from
  the validated mapping list. Host test: `cc -std=c11 -Wall -Itests/host -I. -o /tmp/m450_pgt tests/host/pgt_test.c mali450_pgt.c && /tmp/m450_pgt`.
- `platform_mali450.c`: ring of 16, one job in flight (GP or PP), fence notify through dxgkrnl, 5 s job timeout, 100 ms
  watchdog, reset work item, escape query (`M450_ESCAPE_INFO`), allocation validation against the slab.
- `mali450_abi.h`: `M450_SUBMIT` carries a GP frame (6 registers) or a PP frame (23 registers, 3x12 WB registers,
  per-PP list and stack addresses) plus the mapping list.

If the version probe fails, the driver falls back to display only.

## User mode (`umd/`)
- `m450_pack.[ch]`: OS-free packer and validator for `M450_SUBMIT` (GP frame, PP frame, mapping list). Host test:
  `cc -std=c11 -Wall -Wextra -DM450PACK_HOST_TEST -Itests/host -I. -o /tmp/m450_pack tests/host/pack_test.c umd/m450_pack.c && /tmp/m450_pack`.
- `m450kmt.[ch]` (`libm450kmt.a`, arm64): D3DKMT layer for a Mesa lima winsys: open, escape query, linear buffers,
  lock/unlock, GP and PP submission, per-buffer fence wait, wait-idle. Built like `malikmt`; never run.
- Cross-check against the vendored Mesa `lima_drm.h`: GP frame is 6 registers, PP frame 23, WB 3x12, per-PP list and
  stack addresses, so the ABI shapes match. The submission size and mapping limits are enforced on both sides.
- Lima winsys (in the Mesa submodule, `src/gallium/winsys/lima/d3dkmt/`): emulates the `lima_drm` ioctls over `m450kmt`
  (GET_PARAM, GEM_CREATE/INFO/CLOSE/WAIT/SUBMIT, CTX_CREATE/FREE) with fake fds, a BO table, a 32-bit VA allocator,
  fence-slot BOs, syncobjs and sync files as sequence numbers. Compat headers `cmake/lima/compat/{xf86drm,libsync}.h`.
  The lima driver is patched under `LIMA_D3DKMT` (`lima_fence`, `lima_job`, `lima_bo`, `lima_screen`); `wgl.c` has a
  `GALLIUM_LIMA` hook and a CPU-copy present. Host test: `tests/host/lima_winsys_test.c` (fake `m450kmt`).
- Winsys limits: no DLBU (PP stream forced), at most 64 BOs per job, no heap growth, no
  prime import, flink open only inside a runtime open window (below), at most 4 PPs, 16 open devices.
- Build: `ENABLE_MESA_LIMA` (needs `RK3318_SUPPORT`) passes `-DMESA_LIMA=ON` to the Mesa CMake build
  (`cmake/LimaGenerators.cmake`, `cmake/LimaTargets.cmake`). With `MESA_LIMA=ON` in the existing arm64 cmake-build dir,
  `lima`, `limawinsys` and `mesa_gallium.dll` compile and link, and the DLL exports `lima_d3dkmt_*`. The LiberNT
  top-level path (`ENABLE_MESA_LIMA` through `dll/opengl/mesa_gallium`) was not run end to end.
- The shader disk cache is disabled under `LIMA_D3DKMT` (no ELF build id on Windows). Prime import is not supported.
- The lima driver was never run: not on Windows, not on hardware.
- A NULL screen config (the `wgl.c` path and the UMD path) gets an empty driconf cache; lima reads no options. The same
  fix went into the panfrost D3DKMT winsys with the panfrost defaults.

## Direct3D 9 (`m450d3d9.dll`)
- Target `m450d3d9` in `cmake/LimaTargets.cmake`: softgpuum core plus the shared `frontends/d3d9umd` sources built with
  `D3D9UMD_LIMA`, linked against lima only. `d3d9_ws.h` selects the winsys (lima or panfrost) for screen creation, the
  runtime-resource window, pitch, stride and the open handle; `malid3d9` builds from the same sources unchanged.
- `m450kmt` runtime mode (`m450kmt_open_umd`): allocations, lock, escape, context and submission go through the legacy
  `D3DDDI_DEVICECALLBACKS`, as in `malikmt`. Resource private data magic `'45KR'`, version 1.
- Winsys: `lima_d3dkmt_screen_create_umd`, a one-shot window that ties the next GEM_CREATE (or GEM_OPEN) to a runtime
  resource, an optional surface description for present and a shared blob. Shared resources are opened through
  `WINSYS_HANDLE_TYPE_SHARED`: lima's GEM_OPEN adopts the allocation the runtime opened; the flink name is the allocation
  handle. The BO cache is off for this screen.
- Linear resources: pitch is `align(width, 16) * cpp` (lima's tile-aligned linear layout); creation fails if lima's
  stride differs.
- Caps: VS/PS 2.0, no vertex textures, no volume textures, no DXT, no 32-bit float formats, 4x MSAA except FP16,
  point size 100, EVENT is the only query (lima's occlusion and timestamp results are stubs).
- `ENABLE_MESA_LIMA` builds and stages `m450d3d9.dll` to system32 (verified: `ninja mesa_d3d9_lima_umd`). `OpenAdapter`
  is the only export. `mali_450_reg.inf` sets `UserModeDriverName` to `m450d3d9.dll` for D3D9 and `softgpuum.dll`
  (software) for D3D10/11; WOW64 stays on `softgpuum.dll`. If lima's screen creation fails, D3D9 device creation fails;
  there is no software fallback.
- Host test `tests/host/lima_winsys_test.c` covers the create and open windows, GEM_OPEN adoption and rebind.
  Build (from `LiberNT/`, `M=submodules/mesa`, `D=drivers/directx/mali-450`): `cc -std=c11 -DM450PACK_HOST_TEST -DHAVE_PTHREAD
  -DHAVE_STRUCT_TIMESPEC -D_GNU_SOURCE -I$D/tests/host -I$D/umd -I$D -I$M/include -I$M/src -I$M/src/gallium/winsys/lima/d3dkmt
  -I$M/src/gallium/include $D/tests/host/lima_winsys_test.c $M/src/gallium/winsys/lima/d3dkmt/lima_d3dkmt_{core,va}.c
  $D/umd/m450_pack.c $M/src/c11/impl/threads_posix.c $M/src/util/os_time.c`.
- Compile- and link-verified only. Unverified: the fixed-function and SM2 shaders through lima's gp/ppir compilers, the
  runtime callbacks on the Mali-450 miniport, present, and destroying an opened allocation through `pfnDeallocateCb`
  (mirrors `malikmt`).

## Enable
Build option `RK3318_SUPPORT` (arm64, WDDM >= 2000); on in the H96 Max V11 profile together with `ENABLE_MESA_LIMA`.

## Open items (INFO_NEEDED)
- The user-reported "MP5" is unconfirmed: mainline rk3328 describes Mali-450 MP2. The PP count is the number of contiguous
  `pp0..ppN` entries in the FDT `interrupt-names` (capped at `M450_MAX_PP`, 4); without them it falls back to
  `MALI450_DEFAULT_PP_COUNT` (2).
- PD_GPU idle request (PMU/GRF), `aclk_gpu_pre` mux/divider and GPLL rate are left as firmware set them.
- Hard reset sequence (only soft reset is implemented), PP4-7, DLBU/broadcast, GP out-of-memory heap growth, L2 tuning.
- The 7 interrupt lines (gp, gpmmu, pp, pp0, ppmmu0, pp1, ppmmu1): the ISR reads all status registers; whether dxgkrnl
  connects every FDT line is unobserved.
- INF binds `FDT\rockchip_rk3328-mali`; confirm against the box's own FDT.
- GP and PP jobs are serialised; the user-mode driver must submit them in order.
- GPU DMA is 32-bit: the allocation slab must be below 4 GiB, otherwise submissions fail with `STATUS_INVALID_PARAMETER`.
- Capability ceiling is roughly GLES2/SM2; D3D10/11 hardware acceleration is not possible on this GPU.
