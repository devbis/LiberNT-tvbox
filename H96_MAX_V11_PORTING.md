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
- [Armbian RK3318 Box device tree](https://github.com/armbian/build/blob/main/patch/kernel/archive/rockchip64-6.18/dt/rk3318-box.dts)
- [Armbian RK3318 Box image](https://armbian.com/boards/rk3318-box)
- [Linux RK3328 device tree](https://github.com/torvalds/linux/blob/master/arch/arm64/boot/dts/rockchip/rk3328.dtsi)
- [Linux RK3328 clock description](https://github.com/torvalds/linux/blob/master/drivers/clk/rockchip/clk-rk3328.c)
- [Linux RK3328 USB2 PHY description](https://github.com/torvalds/linux/blob/master/drivers/phy/rockchip/phy-rockchip-inno-usb2.c)
- [RK3328 Technical Reference Manual](https://rockchip.fr/Rockchip%20RK3328%20TRM%20V1.1%20Part1.pdf)

These are reference inputs, not proof that every H96 Max V11 PCB revision has
the same memory wiring, storage, or peripherals. Use the DTB from the running
Armbian installation on this particular box when available.

## Current LiberNT integration

- `profile_h96_max_v11` enables H96 Max V11 boot-media support and packages the
  board DTB at `dtb/rockchip/rk3318-box.dtb` in the preinstalled image. It also
  packages a Linux-protocol legacy uImage containing the transition U-Boot and
  an `extlinux/extlinux.conf` entry. The card's GPT contains the stock RK3318
  Multitool `uboot.img` in Rockchip miniloader format and a matching `trust`
  image. The board's early loader scans these GPT partitions and loads U-Boot
  from the card. That U-Boot scans extlinux and starts the transition image;
  the transition U-Boot then loads LiberNT's EFI application and DTB. This SD
  path does not write eMMC or save its environment. This unit's UART log
  reports 4 GiB of DDR3, so transition U-Boot skips probing the already
  initialized RK3328 DRAM controller. It caps its usable RAM top at
  `0xff000000`, matching the ceiling in the stock Linux boot log.
- Configure with `-DROSCONFIG_PROFILE=profile_h96_max_v11` and provide the
  matching Armbian `rk3318-box.dtb`, Rockchip miniloader-format `uboot.img`
  and RK3318 `trustos.img` from the Multitool BSP through `H96_MAX_V11_DTB`,
  `H96_MAX_V11_UBOOT_IMG`, and `H96_MAX_V11_TRUSTOS_IMG`. Build the transition
  U-Boot with
  `CONFIG_EFI_LOADER=y`, `CONFIG_ENV_IS_NOWHERE=y`, and
  `CONFIG_BOOTCOMMAND="run libernt_efi_boot"`, produce
  `u-boot-dtb.bin`, wrap it with
  `chainload/build-chain-image.sh`, and provide the
  resulting uImage through `H96_MAX_V11_CHAIN_UBOOT_IMAGE`. Since upstream
  U-Boot has no `rk3318-box` tree, its internal control DTB is
  `rk3318-a95x-z2`; the extlinux entry passes the exact Armbian
  `rk3318-box.dtb` from the FAT partition to the transition handoff and EFI
  application. The trust image comes from the RK3318 Multitool BSP. The image
  writer creates a GPT with `uboot` at LBA 16384, `trust` at LBA 24576, the
  EFI partition at LBA 32768, and the NTFS system partition at LBA 163840.
- The profile does not enable Wi-Fi or Amlogic drivers. `RK3318_SUPPORT` only
  builds the Mali-450 WDDM miniport (`MALI450_RENDER_ONLY`, default ON) and,
  with `ENABLE_MESA_LIMA`, the Mesa lima OpenGL ICD. It is OFF in this profile
  until the image is rebuilt and checked with a monitor (see Status below).
- The board's early Rockchip loader scans GPT boot partitions on the SD card.
  UART output from this unit showed it reading LBA 16384 and rejecting an
  Armbian U-Boot FIT (`d0 0d fe ed`) with `tag:LOADER error`; this path expects
  the Rockchip miniloader-format `uboot.img`. The SD image therefore stores the
  Multitool BSP `uboot.img` at LBA 16384, with `trustos.img` at LBA 24576. The
  transition U-Boot remains in the FAT boot partition as an extlinux-loaded
  legacy uImage. This is intended to boot from SD without changing eMMC.
  The Armbian H96 guide also boots its Multitool from SD
  ([guide](https://forum.armbian.com/topic/29325-a-guide-to-installing-armbian-on-the-h96-max-v11/)).
  The audio-jack button entered Android recovery in the captured UART log; leave
  it released for this boot attempt. No eMMC write is part of this SD workflow.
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
  clock/PHY phandles. USB initialization also enables the `vcc_host_vbus` and
  `vcc_otg_vbus` fixed regulators described by the Armbian RK3318 Box DT, using
  its GPIO0 PA0/PA2 assignments and the matching GPIO pinctrl groups. Different
  rail names or pin wiring are left untouched. A display-only WDDM miniport now
  matches the RK3328 VOP and copies the desktop into the firmware POST
  framebuffer. This preserves the bootloader's
  current HDMI mode and does not configure VOP timing, HDMI PHY, hotplug, or
  mode changes. It requires the bootloader/EFI handoff to leave a valid GOP
  framebuffer and the VOP scanout active. Board-specific audio is still not
  implemented.
- The common USB HID, keyboard, and mouse drivers are included in the system
  setup INF set. A wireless keyboard/touchpad receiver that exposes standard
  USB HID interfaces should use these existing drivers once its USB port is
  powered and enumerated.
- The H96 profile now also includes the first RK3328 GMAC2PHY path in the
  existing ARM64 DWMAC miniport. It enables the MAC clocks, configures the
  integrated RMII PHY through the Rockchip GRF, pulses the MAC/PHY resets,
  and uses the DTB's `local-mac-address` or `mac-address`. This path is limited
  to the integrated 10/100 GMAC2PHY at `0xff550000`; the external GMAC2IO/RGMII
  path is not supported. If the board DTB has no valid MAC property, the
  driver deliberately refuses to start instead of assigning an unstable
  address. Whether the Armbian DTB for this board supplies that property still
  needs confirming. Hardware behavior remains unverified.

## Status (measured on the box, December 2026)

| Area | State |
|---|---|
| Boot from SD, desktop | works |
| Video (VOP/HDMI via `rk3328display`) | works; without a monitor dxgkrnl falls back to BasicDisplay |
| CPU scaling (408-1104 MHz, thermal caps) | works (`RK3328_CPUFREQ_SUPPORT`) |
| Wi-Fi BCM4334 (Android firmware and NVRAM) | works; SDIO at 49.5 MHz from CPLL, FTP 1.85 MB/s |
| HDMI audio | works; 100 % slider is -30 dB, no clicks |
| Remote access | telnetd (not started at boot: `sc start telnetd`; no password), FTP deploy, reboot through CRU (`tools/remote`) |
| Mali-450 MP2, kernel | works: GP+PP jobs through interrupts on all 7 lines, render-only WDDM adapter |
| Mali-450 OpenGL (Mesa lima) | works: `GL_RENDERER Mali450`, clear and a triangle read back correctly (`m450gltest.exe`) |
| Direct3D 9 | untested: wined3d (over the lima ICD) needs an attached display output |
| Analog 3.5 mm and S/PDIF audio | not working (nodes fail with 0xc0000182) |

Lessons that are not obvious from the code:

- Do not read the Mali PMU block (0x2000...) or the address 0xff140000: the CPU hangs. The RK3328 power
  controller lives in the GRF (0xff100000). `drivers/directx/mali-450/README.md` has the measured values.
- `ReturnNetBufferLists` through NDIS/tcpip leaked the 384 RX buffers of the Wi-Fi driver; indicating with
  `NDIS_RECEIVE_FLAGS_RESOURCES` fixed it (FTP 49 KB/s to 1.85 MB/s).
- A loaded driver can be renamed and replaced over FTP; a boot-start driver such as `sdbus.sys` and `ntoskrnl.exe`
  need `PendingFileRenameOperations`. A new `mali_450.sys` needs a reboot (and, on this UART, often a key at freeloader).
- `mali_450` has a crash-loop breaker: an unfinished start sets `Disabled`; clear it with
  `reg delete HKLM\SYSTEM\CurrentControlSet\Services\mali_450 /v Disabled`.
- Mesa lima on Windows needed three fixes: `VOID2U64` through `uintptr_t` (`unsigned long` is 32 bit),
  the renderonly stubs in the WGL ICD, and mapping every live BO into each job (lima assumes a persistent GPU VM).

## Bring-up sequence

1. Connect a 3.3 V TTL UART adapter: share GND, connect adapter RX to board TX
   and adapter TX to board RX, and leave the adapter's VCC pin disconnected.
   For the reported blue RK3318_V1.4 PCB, the UART pads are three adjacent
   test pads; identify GND/TX/RX from the board revision and a board-specific
   photo before wiring. A community H96 V11 report uses 1,500,000 baud, 8 data
   bits, no parity, 1 stop bit, and no flow control ([board report and UART
   settings](https://forum.armbian.com/topic/29325-a-guide-to-installing-armbian-on-the-h96-max-v11/?comment=237290&do=findComment)).
   Capture a read-only boot log while leaving Android eMMC untouched.
2. Obtain `rk3318-box.dtb` from Armbian, and use the stock Rockchip
   miniloader-format `uboot.img` and matching RK3318 `trustos.img` from the
   Multitool BSP. Build the GPT SD image with `uboot` at LBA
   16384 and `trust` at LBA 24576.
3. Insert the SD card and power on with UART capture running; do not press the
   recovery button. The early loader should read the SD card's `uboot` partition
   in Rockchip `LOADER` format. If Android still starts, record the UART log and stop there;
   do not write bootloader data or environment to eMMC.
4. Bring up the ARM64 loader handoff, memory map, CPU/GIC/PSCI/timer ACPI
   generation, and UART diagnostics using the board DTB.
5. Bring up DWC3/xHCI and USB2 EHCI/OHCI host controllers, then validate USB
   input and removable storage. The Armbian RK3318 Box DT's VBUS GPIO controls
   are now included in host initialization.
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
The board-specific DDR blob is listed in the [Armbian RK3318 board recipe](https://github.com/armbian/build/blob/main/config/boards/rk3318-box.tvb).
The [U-Boot RAM-boot configuration](https://github.com/u-boot/u-boot/blob/master/board/rockchip/rockchip-ramboot.config)
provides the MaskROM image option, but does not establish compatibility with
this specific RK3318 board or its Android boot configuration.
