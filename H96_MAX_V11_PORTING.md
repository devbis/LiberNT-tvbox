# H96 Max V11 (Rockchip RK3318) port

This is the second ARM64 TV-box target alongside VONTAR X3. The OS image and
ARM64 EFI loader remain common; this board has its own Rockchip boot chain,
DTB, and hardware drivers. Wi-Fi is intentionally excluded until the SP2734C
module support is handled as a separate task.

## Board reference

The H96 Max V11 product specification identifies RK3318, quad-core Cortex-A53,
Mali-450, and 2/4 GB DDR3. Armbian maintains a community `rk3318-box` target
with `rockchip/rk3318-box.dtb`, an `rk3318-box_defconfig` U-Boot build, a Rockchip
DDR blob, and an `idbloader.img` plus `u-boot.itb` boot chain:

- [H96 Max V11 specifications](https://www.h96max.com/products-details/h96-max-v11-android-tv-box)
- [Armbian board configuration](https://github.com/armbian/build/blob/main/config/boards/rk3318-box.tvb)
- [Armbian RK3318 Box image](https://armbian.com/boards/rk3318-box)
- [Linux RK3328 device tree](https://github.com/torvalds/linux/blob/master/arch/arm64/boot/dts/rockchip/rk3328.dtsi)
- [Linux RK3328 clock description](https://github.com/torvalds/linux/blob/master/drivers/clk/rockchip/clk-rk3328.c)
- [RK3328 Technical Reference Manual](https://rockchip.fr/Rockchip%20RK3328%20TRM%20V1.1%20Part1.pdf)

These are reference inputs, not proof that every H96 Max V11 PCB revision has
the same memory wiring, storage, or peripherals. Use the DTB from the running
Armbian installation on this particular box when available.

## Current LiberNT integration

- `profile_h96_max_v11` enables H96 Max V11 boot-media support and packages the
  board DTB at `dtb/rockchip/rk3318-box.dtb` in the preinstalled image.
- Configure with `-DROSCONFIG_PROFILE=profile_h96_max_v11` and provide
  `-DH96_MAX_V11_DTB=/path/to/rk3318-box.dtb`.
- The profile does not enable Wi-Fi or Amlogic drivers. `RK3318_SUPPORT` only
  gates the experimental Mali-450 WDDM scanout fallback and remains OFF in
  this bring-up profile; it is not a 3D driver.
- No Rockchip `idbloader.img`/`u-boot.itb` is bundled or installed yet. The
  first-stage loader must be built and installed separately for this board,
  then configured to launch `EFI/BOOT/BOOTAA64.EFI` and pass the H96 DTB.
- ARM64 early UART discovery now accepts the RK3328 DesignWare APB UART
  described by `/chosen/stdout-path`, provided the DT reports its 32-bit,
  four-byte-stride register layout. ACPI SPCR generation already describes
  this layout. This enables early diagnostics; it does not establish an
  interactive Windows serial logon or prove that a particular PCB routes the
  UART pins to its connector.
- The common DesignWare MMC backend now has RK3328/RK3318 CRU glue for SDMMC,
  SDIO, eMMC, and SDMMC_EXT. It matches the H96 DT compatibles, enables each
  controller's CRU clocks, pulses the matching reset, and runs the controller
  from the 24 MHz crystal. The initial implementation intentionally stays at
  standard-mode clock rates. Board pinctrl and voltage/power sequencing are
  not implemented, and the SP2734C Wi-Fi function remains out of scope.
- Rockchip USB host, Ethernet, HDMI/VPU, and board-specific audio drivers are
  not yet implemented in LiberNT. The H96 profile and MMC glue are bring-up
  pieces; they do not claim a bootable or usable H96 system.

## Bring-up sequence

1. Capture the exact board revision, running Armbian DTB, and read-only UART
   boot log. Keep the Android firmware and internal storage untouched.
2. Prepare a LiberNT boot medium on removable storage. Do not treat USB mass
   storage as a BootROM device: the RK3328 reference boot flow checks eMMC,
   SPI NOR, SPI NAND, and SD in that order, then offers USB OTG download mode.
   Verify the corresponding RK3318 behavior before relying on it.
3. Build a board-compatible Rockchip U-Boot with a RAM-boot path, then use it
   only from RAM to start LiberNT from USB storage. A 2025 U-Boot patch series
   introduced MaskROM RAM boot for RK3328, and the local U-Boot v2026.07 tree
   now contains `rockchip-ramboot.config`. Armbian's RK3318 board recipe names
   `rk3318_ddr_333Mhz_v1.16.bin`; the H96 board DT and RAM-boot flow still need
   adaptation and device confirmation. If RAM boot is unavailable, use a
   removable SD boot only if the existing Android bootloader can chain to it.
   Never use `rkdeveloptool wl`, erase commands, or an Android recovery image
   during this non-destructive bring-up.
4. Bring up the ARM64 loader handoff, memory map, CPU/GIC/PSCI/timer ACPI
   generation, and UART diagnostics using the board DTB.
4. Implement storage and USB host support so the common LiberNT image can
   access its boot and installation media.
5. Add Rockchip HDMI/VPU scanout and then Ethernet. Investigate SP2734C Wi-Fi
   separately after identifying its firmware/NVRAM inputs and SDIO wiring.

The shared ARM64 EFI path can reuse LiberNT's DTB-to-ACPI platform table
generation. Device-specific peripherals still need either FDT-aware drivers or
additional ACPI descriptions.

The RK3328 BootROM reference is the [RK3328 TRM, boot procedure](https://rockchip.fr/Rockchip%20RK3328%20TRM%20V1.1%20Part1.pdf).
The board-specific DDR blob is listed in the [Armbian RK3318 board recipe](https://github.com/armbian/build/blob/main/config/boards/rk3318-box.tvb).
The [U-Boot RAM-boot configuration](https://github.com/u-boot/u-boot/blob/master/board/rockchip/rockchip-ramboot.config)
provides the MaskROM image option, but does not establish compatibility with
this specific RK3318 board or its Android boot configuration.
