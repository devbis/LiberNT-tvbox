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
  board DTB at `dtb/rockchip/rk3318-box.dtb` in the preinstalled image. It also
  packages a Linux-protocol legacy uImage containing the transition U-Boot and
  an `extlinux/extlinux.conf` entry. The stock Android U-Boot enters the
  transition U-Boot through `sysboot` and `bootm`, avoiding the vendor
  U-Boot 2017.09 `source` path that failed while parsing the generated script.
  The transition
  U-Boot's built-in `bootcmd` then loads LiberNT's EFI application and DTB.
  Neither stage writes eMMC or saves environment. This unit's ROM UART log
  reports 4 GiB of DDR3, so transition U-Boot skips probing the already
  initialized RK3328 DRAM controller. It caps its usable RAM top at
  `0xff000000`, matching the ceiling in the stock Linux boot log.
- Configure with `-DROSCONFIG_PROFILE=profile_h96_max_v11` and provide the
  matching `rk3318-box.dtb`, an EFI-enabled Rockchip miniloader-format
  `uboot.img`, and the matching `trustos.img` through `H96_MAX_V11_DTB`,
  `H96_MAX_V11_UBOOT_IMG`, and `H96_MAX_V11_TRUSTOS_IMG`. Build the transition
  U-Boot with `CONFIG_EFI_LOADER=y`, `CONFIG_ENV_IS_NOWHERE=y`, and
  `CONFIG_BOOTCOMMAND="run libernt_efi_boot"`, produce
  `u-boot-dtb.bin`, wrap it with
  `subprojects/h96-max-v11/chainload/build-chain-image.sh`, and provide the
  resulting uImage through `H96_MAX_V11_CHAIN_UBOOT_IMAGE`. Package the
  miniloader image with
  Rockchip's `loaderimage --pack --uboot u-boot-dtb.bin uboot.img 0x800000`;
  this address matches this U-Boot build's `CONFIG_TEXT_BASE`. Since upstream
  U-Boot has no `rk3318-box` tree, its internal control DTB is
  `rk3318-a95x-z2`; the boot script passes the exact Armbian `rk3318-box.dtb`
  from the FAT partition to the transition handoff and EFI application. The
  trust image comes from the RK3318 Multitool BSP. The image writer creates a GPT with
  `uboot` at LBA 16384, `trust` at LBA 24576, the EFI partition at LBA 32768,
  and the NTFS system partition at LBA 163840. The two Rockchip partitions are
  each 4 MiB, matching the vendor miniloader's layout.
- The profile does not enable Wi-Fi or Amlogic drivers. `RK3318_SUPPORT` only
  gates the experimental Mali-450 WDDM scanout fallback and remains OFF in
  this bring-up profile; it is not a 3D driver.
- The H96 SD image follows the RK3318 Android-miniloader path documented by
  the Armbian community: the existing early loader finds GPT partitions named
  `uboot` and `trust` on the SD card, then launches the board's EFI-enabled
  U-Boot and its boot script. This keeps the Android eMMC bootloader intact.
  The H96 guide uses Multitool from SD; a separate community report documents
  booting Armbian from SD while Android remains on eMMC by placing `uboot.img`
  at sector 16384 and `trustos.img` at sector 24576
  ([RK3318/RK3328 forum thread, page 36](https://forum.armbian.com/topic/26978-csc-armbian-for-rk3318rk3328-tv-box-boards/page/36/)).
  The image is intended to boot automatically on power-up with the SD card
  inserted. The audio-jack button entered Android recovery in the captured
  UART log; leave it released for this boot attempt. No eMMC write is part of
  this SD image workflow.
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
- The H96 profile enables the RK3328 DWC3/xHCI glue. It enables the three
  DWC3 CRU clocks and exposes its xHCI core through LiberNT's existing USB
  stack. For RK3328, the glue accepts both `dr_mode = "host"` and the common
  `dr_mode = "otg"` DT setting, then pins the controller to host mode because
  LiberNT currently exposes only the xHCI host interface. The separate USB2
  EHCI/OHCI nodes use a lower filter that enables the RK3328 host clock,
  USB480M PHY clock output, and host PHY port from the controller's FDT
  clock/PHY phandles. The board's VBUS regulator or GPIO is not controlled yet,
  so USB device power still depends on the H96 board wiring and boot firmware
  state. A display-only WDDM miniport now matches the RK3328 VOP and copies the
  desktop into the firmware POST framebuffer. This preserves the bootloader's
  current HDMI mode and does not configure VOP timing, HDMI PHY, hotplug, or
  mode changes. It requires the bootloader/EFI handoff to leave a valid GOP
  framebuffer and the VOP scanout active. Board-specific audio is still not
  implemented.
- The H96 profile now also includes the first RK3328 GMAC2PHY path in the
  existing ARM64 DWMAC miniport. It enables the MAC clocks, configures the
  integrated RMII PHY through the Rockchip GRF, pulses the MAC/PHY resets,
  and uses the DTB's `local-mac-address` or `mac-address`. This path is limited
  to the integrated 10/100 GMAC2PHY at `0xff550000`; the external GMAC2IO/RGMII
  path is not supported. If the board DTB has no valid MAC property, the
  driver deliberately refuses to start instead of assigning an unstable
  address. Whether the Armbian DTB for this board supplies that property still
  needs confirming. Hardware behavior remains unverified.

## Bring-up sequence

1. Connect a 3.3 V TTL UART adapter: share GND, connect adapter RX to board TX
   and adapter TX to board RX, and leave the adapter's VCC pin disconnected.
   For the reported blue RK3318_V1.4 PCB, the UART pads are three adjacent
   test pads; identify GND/TX/RX from the board revision and a board-specific
   photo before wiring. A community H96 V11 report uses 1,500,000 baud, 8 data
   bits, no parity, 1 stop bit, and no flow control ([board report and UART
   settings](https://forum.armbian.com/topic/29325-a-guide-to-installing-armbian-on-the-h96-max-v11/?comment=237290&do=findComment)).
   Capture a read-only boot log while leaving Android eMMC untouched.
2. Obtain `rk3318-box.dtb` from an Armbian image for this exact board revision,
   and use the matching RK3318 `trustos.img` from Multitool's `bsp` directory.
   Package the EFI-enabled U-Boot as Rockchip `uboot.img` and build the GPT SD
   image with named `uboot` and `trust` partitions.
3. Insert the SD card and power on with UART capture running; do not press the
   recovery button. The early Android miniloader should select the SD boot
   partitions before it falls back to Android on eMMC. If Android still starts,
   record the miniloader's `find part:uboot` / `find part:trust` lines and stop
   there; do not write bootloader data to eMMC.
4. Bring up the ARM64 loader handoff, memory map, CPU/GIC/PSCI/timer ACPI
   generation, and UART diagnostics using the board DTB.
5. Bring up DWC3/xHCI and USB2 EHCI/OHCI host controllers, then validate USB
   input and removable storage. USB2 VBUS control still needs board wiring data.
6. Validate the firmware-framebuffer HDMI path, then add native Rockchip VOP
   modesetting and HDMI hotplug/audio. Investigate SP2734C Wi-Fi separately
   after identifying its firmware/NVRAM inputs and SDIO wiring.

The shared ARM64 EFI path can reuse LiberNT's DTB-to-ACPI platform table
generation. Device-specific peripherals still need either FDT-aware drivers or
additional ACPI descriptions.

### UART boot-path notes

The captured Android U-Boot shell has no `bootefi` command. Its `distro_bootcmd`
can read `extlinux/extlinux.conf` from the SD FAT partition and use `sysboot`
to load the transition U-Boot and DTB. The transition U-Boot has its own
built-in `bootcmd` for loading the EFI application. At the Android shell,
`mmc list` and
`part list mmc 1` are safe read-only inspection commands. Do not run `saveenv`,
`mmc write`, or flash/erase commands.

The RK3328 BootROM reference is the [RK3328 TRM, boot procedure](https://rockchip.fr/Rockchip%20RK3328%20TRM%20V1.1%20Part1.pdf).
The RAM-boot candidate is described in the [U-Boot MaskROM RAM-boot patch
series](https://lists.denx.de/pipermail/u-boot/2025-August/595680.html); it is
not yet evidence that an RK3318 H96 board can use that flow.
