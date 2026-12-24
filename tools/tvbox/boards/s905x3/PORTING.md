# Vontar X3 (Amlogic S905X3) port

This document tracks the first LiberNT ARM64 TV-box target. The goal is to boot
LiberNT through a UEFI application handoff and reach the desktop. Board support
must remain separate from architecture-wide ARM64 code so other TV boxes can
reuse the common parts.

## Current support

LiberNT already builds an ARM64 UEFI boot image using the standard
`EFI/BOOT/BOOTAA64.EFI` path. The ARM64 kernel and common HAL exist, but this
does not establish support for the S905X3 peripherals or for the Vontar X3 boot
firmware. The `profile_vontar_x3` ARM64 build profile selects the `sdbus`
package and adds the DTB selected by the working Armbian installation to the
EFI boot partition at `dtb/amlogic/meson-sm1-hk1box-vontar-x3.dtb`. The FAT
boot partition also carries a U-Boot script that searches USB partitions for
LiberNT's ARM64 EFI loader, loads this exact board DTB, and calls `bootefi`.
This does not establish that the firmware loads the script or that LiberNT
boots successfully. The image still needs a Vontar-compatible Amlogic
second-stage U-Boot (`u-boot.ext`) for the toothpick multiboot path.
There is no S905X3-specific HAL extension. The Vontar profile selects the
Meson SD, USB, and Ethernet drivers and the common ARM64 CYW43xx Wi-Fi driver.
An ARM64 `bootcd` image build completed after these drivers and the eMMC reset
sequence were added. The image has not been booted or validated on hardware;
this build result establishes compilation and packaging only.

U-Boot can launch UEFI applications with `bootefi` when built with its EFI
support. The board must also provide a usable ACPI description or a device tree
that LiberNT's ARM64 loader and kernel can consume. The U-Boot EFI interface
alone does not supply missing platform support. See the official
[U-Boot `bootefi` command documentation](https://docs.u-boot.org/en/latest/usage/cmd/bootefi.html).

## Source audit

The sibling `../u-boot` directory contains a shallow clone of upstream U-Boot
(`master`, commit `ece349ad`, v2026.07). It has S905X3 support and reference
board configurations, including SEI610 and Banana Pi M2 Pro/M5, but no Vontar
X3 board configuration or Vontar X3 device tree. Its `sei610_defconfig`
resolves with `EFI_LOADER`, `CMD_BOOTEFI`, `CMD_BOOTEFI_BINARY`, and
`CMD_BOOTEFI_BOOTMGR` enabled, so U-Boot EFI execution is available in that
reference configuration. This does not establish that the Vontar stock
bootloader has those options or that the SEI610 firmware image is suitable for
the Vontar board.

Armbian's Amlogic model database maps Vontar X3/HK1 Box to
`meson-sm1-hk1box-vontar-x3.dtb`. The board description therefore exists in the
Armbian boot stack even though it is absent from this upstream U-Boot clone.
Use the DTB actually loaded by the working Armbian installation as the target
input; board variants and Armbian releases can select different blobs.

The running Armbian host `192.168.70.44` reports `HK1 Box/Vontar X3`, kernel
`6.18.48-ophub`, and selects
`/dtb/amlogic/meson-sm1-hk1box-vontar-x3.dtb` in `/boot/uEnv.txt`. A read-only
copy of that selected DTB and its decompiled form are in the sibling
`../vontar-x3` directory. The selected tree describes four Cortex-A55 CPUs,
PSCI 1.0 via SMC, a GIC-400, and the ARMv8 architectural timer. The live
`/proc/device-tree` confirms the board model, `amlogic,sm1` SoC compatible,
`serial0:115200n8` stdout path, and Meson UART compatible strings. The installed
`/boot/u-boot.ext` identifies itself as U-Boot 2024.01 Armbian G12A and contains
`bootefi` / `bootefi bootmgr`; its EFI binary path loads
`efi/boot/bootaa64.efi` and passes an FDT. The current Armbian `boot.scr`
instead loads the Linux kernel, initrd, and selected DTB and calls `booti`.
There is no `BOOTAA64.EFI` under `/boot`, so EFI execution is available in the
installed U-Boot binary but is not the current Armbian boot path. This confirms
a plausible EFI entry point without yet proving a LiberNT handoff.

The installed U-Boot binary's built-in default is
`fdtfile=amlogic/meson-g12a-sei510.dtb`, and that DTB is also present on the
boot partition. Its EFI scan checks that default filename under `/`, `/dtb/`,
and `/dtb/current/` before launching EFI. Therefore the EFI boot path must
explicitly select the Vontar X3 DTB; reusing the current Linux `FDT=` setting
does not establish that U-Boot will pass the same tree to LiberNT.

Upstream U-Boot's `bootefi bootmgr` loads an EFI image from `BootNext` or
`BootOrder`; it does not itself mean “scan removable media for BOOTAA64.EFI”.
For an EFI boot option without its own FDT path, U-Boot uses `fdtfile` and looks
for that DTB on the EFI image's filesystem under `/dtb/`, `/`, `/dtb/current/`,
then `/dtbs/` ([boot manager](https://github.com/u-boot/u-boot/blob/ece349ade2973e220f524ce59e59711cc919263f/lib/efi_loader/efi_bootmgr.c),
[FDT loader](https://github.com/u-boot/u-boot/blob/ece349ade2973e220f524ce59e59711cc919263f/lib/efi_loader/efi_fdt.c)).
The first board trial should use a removable FAT partition containing
`EFI/BOOT/BOOTAA64.EFI` and
`dtb/amlogic/meson-sm1-hk1box-vontar-x3.dtb`, then load both files explicitly
at the U-Boot prompt and call `bootefi <image-address>:<image-size>
<fdt-address>`. Check `kernel_addr_r` and `fdt_addr_r` (or chosen addresses) do
not overlap the loaded image and DTB. This bypasses BootOrder for the trial;
use only volatile environment changes and do not run `saveenv`.

The Vontar X3 profile now places `boot.scr` at the boot-partition root. It
starts USB host support in U-Boot, searches USB partitions 1 on devices 0
through 7 for `EFI/BOOT/BOOTAA64.EFI`, loads the Vontar X3 DTB, and invokes
`bootefi`. This is the automatic handoff once a compatible U-Boot has loaded
the script. To include the required Amlogic second-stage bootloader in the
image, set `-DVONTAR_X3_UBOOT_EXT=/path/to/u-boot.ext` when configuring. Without
that input the image does not contain the bootloader bootstrap for toothpick
multiboot.
The script image can be regenerated from `boot.cmd` with
`mkimage -A arm64 -T script -C none -n "LiberNT Vontar X3 USB EFI handoff" -d boot.cmd boot.scr`.

Read-only inspection of the working Armbian installation found its
`/boot/u-boot.ext`: U-Boot `2024.01-dirty` Armbian G12A, 851352 bytes, SHA-256
`877c6f7079ded3ccf05d79d333e75de7c3a374902a788c6b07785a52b9205702`. This is
a useful hardware reference; it matches that installation's
`/boot/u-boot-s905x2-s922.bin`. It can be supplied through
`VONTAR_X3_UBOOT_EXT` without writing to the working Armbian system.

The SHA-256 also exactly matches Armbian's published
[`u-boot-s905x2-s922` binary](https://github.com/armbian/build/blob/9ed5bdb4f0a5faaa75505374984d1e53e7f62ac2/packages/bsp/aml-s9xx-box/boot/u-boot-s905x2-s922)
at merge commit `9ed5bdb`, from PR [#6214](https://github.com/armbian/build/pull/6214).
The same bytes are published in
[`ophub/u-boot`](https://github.com/ophub/u-boot/commit/189e6d071699f7d4a4ddec732b12e1b29244585e).
This identifies the binary's published artifact lineage rather than relying
only on its U-Boot banner. The host's `BUILD_REPOSITORY_COMMIT=cdbfdec` field
does not resolve to a public commit in `armbian/build` and should not be used
as the U-Boot source revision.

Armbian's [build notes](https://github.com/armbian/build/blob/9ed5bdb4f0a5faaa75505374984d1e53e7f62ac2/packages/bsp/aml-s9xx-box/boot/build-u-boot/readme.txt)
document a source build from upstream U-Boot `v2024.01`, applying the
[Armbian patch](https://github.com/armbian/build/blob/9ed5bdb4f0a5faaa75505374984d1e53e7f62ac2/packages/bsp/aml-s9xx-box/boot/build-u-boot/u-boot-s905x2-s922.patch),
then running `make sei510_defconfig` and `make`. The `v2024.01` tag resolves
to upstream commit `866ca972d6c3cabeaf6dbac431e8e08bb30b3c8e`. The patch adapts
the SEI510 configuration for the generic Amlogic TV-box boot path and enables
EFI. The result uses the SEI510/G12A default DTB, so LiberNT's script must
continue to load the Vontar X3 DTB explicitly. The recipe is for the published
S905X2/S922 artifact; its presence on the working S905X3 installation is
evidence for this reference device, not proof that this build is a common
bootloader for other ARM64 TV boxes. Armbian's notes describe the historical
U-Boot work as based on hexdump0815's
[`readme.gxy`](https://github.com/hexdump0815/u-boot-misc/blob/master/readme.gxy).

This is enough to reconstruct the documented build inputs; a rebuild has not
been run, so bit-for-bit reproducibility is not yet established. For a
maintained LiberNT build recipe, pin the upstream U-Boot v2024.01 commit, the
Armbian patch and merge commit, and the compiler/toolchain. The installed
binary reports the AArch64 GCC 11.4.0 Ubuntu 22.04 toolchain. Keep the binary
as an explicit external input until that recipe is recorded and the project
decides to vendor build outputs.

### Initial display through UEFI GOP

The generic display handoff is already wired. The UEFI loader reads the GOP
mode in `FwGetFrameBuffer`, records it in the loader block, and the kernel's
INBV layer retains that information. The default WDDM build includes
`BasicDisplay.sys` and registers its root fallback. On WDDM 3.2,
`SoftGpuPlatformQueryStart` first asks dxgkrnl for POST display ownership, then
uses the loader GOP framebuffer when no POST framebuffer is available. The
Vontar profile therefore needs no additional graphics package for this
fallback. The software display fallback now accepts the common 32-bit
BGR/XRGB GOP masks and can copy rendered pixels into that scanout buffer.
Physical mode availability and scanout persistence remain unverified.

The documented `sei510_defconfig` also enables U-Boot video, the Meson video
driver, and the simple-framebuffer driver; the installed binary contains GOP
and Amlogic simple-framebuffer strings. This is static evidence that the
candidate bootloader includes the relevant display code, not proof that it
registers a usable GOP mode on this Vontar X3. The selected DTB has its HDMI
simple-framebuffer node disabled, so the initial desktop path depends on GOP
being exposed and scanout remaining active through the handoff. This fallback
does not provide native Amlogic VPU modesetting or Mali acceleration.

### Native VPU scanout

The `mesonsm1vpu` ARM64 WDDM display miniport binds to the G12A/SM1 VPU node in
the selected Vontar X3 DTB. It reads the active output size from the VPU,
allocates its primary framebuffer below the 32-bit DMA limit, and programs the
VPU canvas and OSD1 plane to scan out the LiberNT desktop. The driver saves and
restores the OSD and canvas state when it starts and stops.

When the boot firmware already drives HDMI, this driver inherits the display
mode, VPU clocks, VENC timing, HDMI transmitter setup, and PHY state. If it does
not, `Msm1HdmiColdStart` brings up a fixed 1920x1080p60 output. When hot-plug is
detected it also reads the sink EDID through the DesignWare DDC master and logs
the preferred timing, whether VIC 16 or a 1080p60 detailed timing is advertised,
and whether the sink is HDMI; this is diagnostic only. The driver still cannot
change resolution, because each mode needs its own HDMI PLL, ENCP and frame
composer parameters, which are unverified without hardware.
Build integration is present; runtime behavior on Vontar X3 remains unverified.
Mali-G31 acceleration is a separate driver and is not provided by this scanout
path.

### Read-only runtime inventory

The working Armbian reference (`6.18.48-ophub`) identifies the following
devices on this Vontar X3:

- Display: `meson-drm` VPU at `0xff900000`, HDMI transmitter at `0xff600000`,
  and a connected `HDMI-A-1` output at 1920x1080. Linux also registers a
  720x576 `x8r8g8b8` simple framebuffer at `0xf4e5b000`.
- GPU: Mali-G31 at `0xffe40000`, handled by Linux `panfrost`.
- Wi-Fi: SDIO device `02d0:4339` on `mmc0:0001`, handled by `brcmfmac` using
  the `brcmfmac4339-sdio` firmware.
- Bluetooth: SDIO function 3 binds to `btsdio`, but its HCI controller stays
  down with zero traffic. The active controller is the UART HCI child of
  `uart_A` at `0xffd24000`; Linux identifies it as BCM4335C0 and loads
  `BCM4335C0.hcd`. This is the Bluetooth half of the AP6335i BCM4339 combo
  module, not a second radio. The DT `serial0` console alias still points to
  the separate AO UART at `0xff803000`.
- Ethernet: Amlogic MAC at `0xff3f0000` with an RTL8211F Gigabit PHY using
  RGMII; this matches the existing G12A Ethernet miniport target.
- Audio: an `amlogic,axg-sound-card` named `HK1-BOX`, with the HDMI transmitter
  audio path present in the loaded Linux driver set.

This inventory comes from read-only inspection of the working Armbian host and
its selected DTB. It identifies the reference board's devices; it does not
claim LiberNT support for them. For the first visible desktop, use the
existing BasicDisplay software fallback before attempting Mali or VPU drivers.
Broadcom SDIO Wi-Fi now has an initial common ARM64 driver integration for the
BCM4339 found in this reference box. It remains unvalidated on hardware, and
other TV boxes may use different radio modules. The ARM64 SDIO
controller, function transport, and CYW43xx miniport targets have now compiled
with this board's firmware and NVRAM selected as build inputs; the driver has
not been run on the physical board.

### HDMI audio implementation status

The ARM64 Vontar X3 profile now includes `mesonsm1hdmi.sys`, a PortCls WaveRT
render driver for the audio graph in the selected DTB. At start, it resolves
the card's FDT phandles and maps the FRDDR_A, TDMOUT_B, audio clock controller,
TOHDMITX, and DesignWare HDMI register blocks. The initial stream format is
48 kHz, 16-bit stereo PCM. The driver programs the DDR ring, I2S route, HDMI
audio packet/channel-status registers, volume/mute, period notifications, and
HDMI hot-plug state.

This path assumes that the board's MPLL2 parent is available at 294.912 MHz
and that a display driver or firmware has already established a valid HDMI
video mode and TMDS clock. LiberNT's current display path is a GOP framebuffer
fallback; the audio driver does not configure the VPU, select a video mode, or
read the sink's ELD to choose its audio capabilities. The driver target builds,
but playback and HDMI hot-plug detection have not been tested on the Vontar X3.
Treat this as implementation in source, not verified working audio.

### BCM4339 Bluetooth UART implementation status

The active Bluetooth path is the `brcm,bcm43438-bt` child of Meson's `uart_A`
at `0xffd24000`. The Vontar profile now builds and installs `brcmbtuart.sys`
for that FDT node. The driver reads the parent UART, clock-controller, and
`shutdown-gpios` data from FDT, initializes the Meson UART with RTS/CTS, powers
up the controller, sends the Broadcom HCD patch records, switches both ends to
the DT's 2 Mbaud rate, and publishes an HCI radio through LiberNT's BTHX
miniport interface. The patch download follows the HCI command sequence used
by Linux's Broadcom Bluetooth support
([Broadcom HCD loader](https://kernel.googlesource.com/pub/scm/linux/kernel/git/torvalds/linux/+/refs/heads/master/drivers/bluetooth/btbcm.c),
[Broadcom UART driver](https://github.com/torvalds/linux/blob/master/drivers/bluetooth/hci_bcm.c)).

The TV box build passes the `drivers/bluetooth/brcmbtuart/fw` directory as
`BRCM_BT_FIRMWARE_DIR` to stage the Armbian reference unit's `BCM4335C0.hcd`.
The driver target builds with this integration, but the
radio startup, discovery, pairing, and input/audio profiles have not been
tested on hardware. This is an initial Vontar X3 / SM1 UART transport, not yet
a generic Bluetooth implementation for all ARM64 TV boxes.

### BCM4339 SDIO Wi-Fi implementation status

Read-only inspection of the running Armbian host shows SDIO functions 1 and 2
with ID `02d0:4339`, both handled by `brcmfmac`,
and function 3 with class 2 handled by `btsdio`. The MMC host negotiated
SDR104. Its kernel log identifies the radio as `BCM4339/2`, loads
`brcmfmac4339-sdio.bin`, and selects the board configuration
`brcmfmac4339-sdio.amlogic,sm1.txt`. Linux reports that no CLM or TX-capability
blob is present and continues with limited channel availability.

LiberNT already has the generic SDIO function enumeration and a Broadcom
FullMAC miniport in `drivers/network/dd/cyw43455`. The new
`CYW43XX_WIFI_SUPPORT` option builds the function-1 transport and function-2
miniport independently of Raspberry Pi, Apple, or Vontar flags. The Vontar
profile selects both packages and the service registry entry. Existing
Raspberry Pi and MacBook profiles also select the shared option, preserving
their CYW43xx build paths. Both INF files now include the Vontar radio's
`02d0:4339` function IDs; function 3 remains available to Bluetooth.

The BCM4339 chip table selects the CR4 core, TCM base `0x180000`, board
NVRAM, and 4339 SDIO transfer watermarks. It derives TCM size from the CR4
capability and bank registers. The Vontar radio reports chipcommon ID `0x4335`
at revision 2 behind SDIO product ID `0x4339`; the miniport maps that supported
function-2 device to the BCM4339 profile. These chip ID, RAM base/size, and
watermark choices follow the upstream Linux BCM4339 mappings and register
handling ([chip and RAM handling](https://github.com/torvalds/linux/blob/master/drivers/net/wireless/broadcom/brcm80211/brcmfmac/chip.c),
[SDIO firmware and watermark settings](https://github.com/torvalds/linux/blob/master/drivers/net/wireless/broadcom/brcm80211/brcmfmac/sdio.c)).
LiberNT's implementation is independent; Linux is the hardware reference, not
a source of copied code.

The firmware loader accepts BCM4339 without a CLM blob and leaves regulatory
defaults to firmware. As on the reference Linux installation, regulatory
availability may be limited without CLM data. Firmware and board calibration
NVRAM come from the reference Armbian installation. `linux-firmware` lists the BCM4339 binary
under Broadcom's firmware license, which permits distribution only for use
with the corresponding Broadcom IC and requires a copy of the agreement
([firmware listing](https://kernel.googlesource.com/pub/scm/linux/kernel/git/firmware/linux-firmware/%2B/refs/heads/main/WHENCE),
[Broadcom license](https://kernel.googlesource.com/pub/scm/linux/kernel/git/firmware/linux-firmware/%2B/refs/tags/20240115/LICENCE.broadcom_bcm43xx)).
The build stages that license beside the firmware and refuses the firmware
input unless the license input is also supplied. The X3 build uses `blobs/nvram_4339.txt`, copied from
`brcmfmac4339-sdio.amlogic,sm1.txt` without the reference unit's macaddr line or trailing spaces.
It is staged as `brcmfmac4339-sdio.txt`. The BCM4339 loader
removes a fixed `macaddr=` entry from this file so the firmware uses the
radio's per-device address rather than the source file's address.

The function-1 transport exposes a per-card control interface, while the
network miniport attaches to function 2. The miniport now retries discovery of
the matching function-1 interface for up to five seconds, covering the PnP
start-order race between the two function drivers. The general SDIO bus
enumerator publishes the functions independently, and function 3 remains
available to the board's Bluetooth path.

The TV box workflow takes the Wi-Fi firmware and license from
`drivers/network/dd/cyw43455/fw` and the calibration from this board's
`blobs/` directory.
Before uploading the system it compares all four radio files in
`Windows/system32/drivers/brcm` against their build inputs.

The generic CYW43xx build option does not select NVRAM from the live DTB at
runtime. Each board image must supply the NVRAM that matches its radio and RF
layout. Firmware and calibration files are not checked into LiberNT.

The upstream Linux FullMAC driver has an explicit BCM4339 chip and firmware
mapping, which confirms that this SDIO radio family is supported by the
brcmfmac protocol stack ([chip/firmware mapping](https://github.com/torvalds/linux/blob/master/drivers/net/wireless/broadcom/brcm80211/brcmfmac/sdio.c),
[chip IDs](https://github.com/torvalds/linux/blob/master/drivers/net/wireless/broadcom/brcm80211/include/brcm_hw_ids.h),
[SDIO IDs](https://github.com/torvalds/linux/blob/master/include/linux/mmc/sdio_ids.h)).
This is a reference for compatible behavior, not proof that LiberNT's BCM4339
implementation works on the board; hardware validation is still required.

Implementation is complete for the initial BCM4339 Wi-Fi source integration.
On the separate test device, verify function enumeration, firmware and NVRAM
download, firmware startup, scan/connect, regulatory behavior, and suspend/resume
before claiming working Wi-Fi. Bluetooth now has a separate UART/HCI source
integration; the unused SDIO function-3 path is not implemented.

The selected DTB's `stdout-path` is `serial0:115200n8`; `serial0` points to the
Meson AO UART at `0xff803000`, compatible with `amlogic,meson-g12a-uart`,
`amlogic,meson-gx-uart`, and `amlogic,meson-ao-uart`. LiberNT's ARM64 FDT
detection accepts all three compatible strings, and its early UART uses the
FIFO and status registers for polled transmit and receive. It relies on
U-Boot leaving the UART configured and does not reset it or change the clock or
baud rate. The register offsets and FIFO status bits were checked against the
BSD-3-Clause ARM Trusted Firmware Meson console implementation
([source](https://android.googlesource.com/platform/external/arm-trusted-firmware/+/58c74ace01758f068ba392ca48a015116fe563cf/drivers/amlogic/console/aarch64/meson_console.S));
the LiberNT backend is an independent implementation. The FDT-to-ACPI path
still does not emit an SPCR entry for Meson UART, because its current SPCR
mapping supports PL011 and 16550 interfaces. Physical-board output remains to
be validated.

LiberNT already has a common FDT PnP path. The selected tree exposes three
`amlogic,meson-axg-mmc` hosts: `sd_emmc_a` at `0xffe03000` is a 4-bit,
non-removable SDIO host; `sd_emmc_b` at `0xffe05000` is a removable 4-bit slot
with a card-detect GPIO; and `sd_emmc_c` at `0xffe07000` is non-removable,
8-bit, and advertises MMC DDR/HS200. The tree aliases these hosts as `mmc0`,
`mmc1`, and `mmc2`, respectively. The BCM4339 Wi-Fi radio is on `mmc0` (`sd_emmc_a`)
and uses the `sdio-pwrseq` node. The Armbian root partition is
`/dev/mmcblk2p2`, so the system eMMC is on `mmc2` (`sd_emmc_c`), not the Wi-Fi
host. Linux supports the S905/GX/AXG Meson SD/eMMC controller through its
`meson-gx-mmc` driver; that implementation is the register-level reference for
the independent LiberNT host backend
([upstream Linux driver](https://github.com/torvalds/linux/blob/master/drivers/mmc/host/meson-gx-mmc.c)).

An initial Meson AXG backend is implemented in `drivers/bus/sd/meson.c`. It
reads the host's FDT bus width, assigned clock rate, and removable status,
configures the SM1/G12A clock and AXG reset providers, and transfers data
through a 32-bit DMA bounce buffer (1 MiB). A single command carries at most
511 blocks, so longer transfers run as a descriptor chain (first descriptor
issues the command, later ones set `NO_CMD`, the last sets `END_OF_CHAIN`),
following the Linux `meson-gx-mmc` layout. A removable slot reports card
presence from its DT `cd-gpios` line (G12A peripheral GPIO input register) and
is polled every 250 ms with a two-sample debounce, feeding the same insertion
and removal worker the SDHCI hosts use. When the DT advertises
`cap-sd-highspeed`/`cap-mmc-highspeed` and a `max-frequency` of at least 50 MHz,
the host reports High Speed and switches its clock mux to `fclk_div2` (1 GHz)
for rates above the 24 MHz crystal input; the common layer verifies the card
still answers and falls back to 25 MHz otherwise. The reference board's SD slot
is capped at 25 MHz by its DT, so only the eMMC host qualifies. None of this has
run on hardware. HS200 (needs CMD21 tuning and the ADJUST register) and DDR52
(needs `CFG_DDR` and a doubled module clock) are not implemented. The
current ARM64 `sdbus.sys` build includes the Wi-Fi and eMMC power-sequence
paths, but they have not run on S905X3 hardware. For `sd_emmc_a`, the
backend now reads the `mmc-pwrseq-simple` reset GPIO and `pwm-clock` description,
configures the SDIO and PWM_E pinmux, SDIO pull-ups and drive strength, starts
the 32-kHz output, holds the radio in reset while the host is initialized, and
then releases reset. For `sd_emmc_c`, it accepts the board's
`mmc-pwrseq-emmc` reset GPIO, applies the eMMC BOOT pin groups from
`pinctrl-0`, then pulses the active-low eMMC reset and waits for the settle
interval before card enumeration. Both sequences use the G12A peripheral GPIO
controller. The eMMC path stays at conservative default timing (up to 24 MHz on
this 24-MHz input unless the High Speed path above is selected) and does not
claim HS200 or DDR support. The implementation
currently supports the first fixed PWM parent and PWM channel 0 for Wi-Fi. It
does not implement card power-off or suspend/resume sequencing. This initial
bring-up path remains unverified on the physical board.

GPIO numbering, G12A pin groups and bank register layouts were cross-checked
against the public Linux G12A pinctrl and GPIO binding sources; PWM channel
register fields and MMC power-sequence behavior were studied from the public
Linux PWM, pinctrl, and MMC implementations. The eMMC sequence uses the upstream
reset pulse timing (assert for 1 µs, release, then wait 200 µs) and the board
DTB's active-low reset flag. LiberNT code is a separate implementation
([pinctrl source](https://codebrowser.dev/linux/linux/drivers/pinctrl/meson/pinctrl-meson-g12a.c.html),
[GPIO binding](https://codebrowser.dev/linux/linux/include/dt-bindings/gpio/meson-g12a-gpio.h.html),
[PWM source](https://codebrowser.dev/linux/linux/drivers/pwm/pwm-meson.c.html),
[simple MMC power-sequence source](https://codebrowser.dev/linux/linux/drivers/mmc/core/pwrseq_simple.c.html),
[eMMC reset-sequence source](https://github.com/torvalds/linux/blob/master/drivers/mmc/core/pwrseq_emmc.c)).

The eMMC software setup is in place, but reliable initialization and block
reads on `sd_emmc_c` still require a device run to confirm controller timing,
storage enumeration, and block I/O. The Wi-Fi code includes SDIO function
enumeration, BCM4339 attach, and firmware/NVRAM download; the ARM64 image build
completed, but successful radio startup, scan, and connection still require a
device run. The removable slot, larger DMA transfers, and higher speed modes
can follow after these basic paths are validated on a device.

The shared ARM64 DWC3 glue includes the initial S905X3 USB2 host path in
`drivers/usb/arm64dwc3`. It powers the SM1 USB domain, enables the wrapper
clock and reset from the supplied FDT, initializes both G12A USB2 PHYs, selects
host mode, configures the DWC3 core, and exposes its xHCI registers and
interrupt to the existing `usbxhci` driver. The board DTB declares a separate
USB3/PCIe combo PHY; SuperSpeed remains disabled until that PHY's CR bus setup
and PCIe/USB mux sequence are implemented. The DWC2 peripheral controller is
also not brought up by this host driver. Neither the MMC nor USB backend has
been validated on the physical board.

HDMI cold start exists for one fixed mode only (1920x1080p60, VIC 16); other
modes remain unimplemented. An initial Ethernet
miniport for the Amlogic G12A/SM1 DWMAC 3.70a is in
`drivers/network/dd/mesong12dwmac`; it is enabled by
the Vontar X3 profile and has been included in the ARM64 image build, but has
not been run on the board. The same miniport now has an RK3328 GMAC2PHY path
for the H96 Max V11 profile; it enables RK3328 CRU clocks, configures the
integrated 10/100 RMII PHY through GRF, and requires a valid MAC address in the
board DTB. Neither Ethernet path has been run on hardware. The Amlogic path reads
the board's MAC efuse cell through the Amlogic secure monitor, configures the
Meson RGMII timing block and MDIO mux, negotiates with the external Clause 22
PHY, and uses the DWMAC 3.70a descriptor and DMA register layout. Its first
version now reads the external PHY's `reset-gpios` and timing properties from
the board DTB and pulses the selected G12A `GPIOZ` line before probing the PHY.
It applies the active-low/open-drain flags and the assert/deassert delays. This
GPIO register path currently supports the G12A peripheral `GPIOZ` bank used by
the selected Vontar DTS; other Meson pin banks need their own register mapping.
The CPU, GIC, PSCI, and timer descriptions match existing ARM64 FDT-to-ACPI
support. Meson UART uses its own FIFO/control/status registers
([upstream driver](https://github.com/torvalds/linux/blob/master/drivers/tty/serial/meson_uart.c)).
SPCR revision 2 and later use the standardized serial subtypes from DBG2, and
the subtype list has no Meson UART entry
([SPCR](https://learn.microsoft.com/en-us/windows-hardware/drivers/bringup/serial-port-console-redirection-table),
[DBG2](https://learn.microsoft.com/en-us/windows-hardware/drivers/bringup/acpi-debug-port-table)).
The generator therefore leaves SPCR out for Meson instead of claiming its
registers are PL011 or 16550. The ARM64 loader already discovers the console
through the DTB's `/chosen/stdout-path` and passes the Meson UART interface to
the kernel. A firmware-visible ACPI serial device would require a separate
Meson UART driver and ACPI device description.

The USB register sequence follows the upstream Linux Meson G12A wrapper,
USB2 PHY, SM1 power-domain, and clock descriptions
([USB wrapper](https://github.com/torvalds/linux/blob/master/drivers/usb/dwc3/dwc3-meson-g12a.c),
[USB2 PHY](https://github.com/torvalds/linux/blob/master/drivers/phy/amlogic/phy-meson-g12a-usb2.c),
[SM1 power domain](https://github.com/torvalds/linux/blob/master/drivers/pmdomain/amlogic/meson-ee-pwrc.c),
[G12A clock tree](https://github.com/torvalds/linux/blob/master/drivers/clk/meson/g12a.c)).
LiberNT implements the sequence independently. The driver supports the G12A
and SM1 clock providers and applies the SM1 USB power-domain sequence when the
FDT describes that domain, as it does on Vontar X3.

The Ethernet audit found that the selected tree describes a Synopsys DWMAC
3.70a at `0xff3f0000` and an Amlogic timing-control range at `0xff634540`.
It uses RGMII with a 2 ns transmit delay, an external PHY behind the Meson G12A
MDIO mux, an SM1 power-domain reference, and an efuse-backed `eth_mac` NVMEM
cell. The existing `jh7110gmac` NDIS miniport targets Synopsys DWMAC QoS 5.x
and has StarFive-specific clocks, resets, and PHY setup, so it is not a direct
hardware backend for this MAC. The upstream Meson G12A glue confirms the
separate timing-control block and RGMII delay programming
([Linux `dwmac-meson8b.c`](https://github.com/torvalds/linux/blob/master/drivers/net/ethernet/stmicro/stmmac/dwmac-meson8b.c)).
Read-only MDIO enumeration on the working Armbian system found the external
PHY ID `0x001cc916` on mux channel 0 and the internal EPHY ID `0x01803301` on
channel 1. Mainline Amlogic device trees identify `0x001cc916` as a Realtek
RTL8211F gigabit PHY ([example DTS](https://github.com/torvalds/linux/blob/master/arch/arm64/boot/dts/amlogic/meson-g12b-odroid-n2.dtsi)).
The link speed and duplex were not captured. The initial Amlogic miniport
implementation is in `drivers/network/dd/mesong12dwmac`; the StarFive DWMAC QoS
5.x descriptor datapath is not a register-compatible substitute. Remaining
Ethernet work is to build and validate the driver on the separate test device,
then refine PHY and link behavior from hardware results. The PHY reset pulse
uses the G12A GPIO bank and pinctrl mappings from
[Linux's G12A pinctrl description](https://github.com/torvalds/linux/blob/master/drivers/pinctrl/meson/pinctrl-meson-g12a.c)
and [Meson GPIO register calculations](https://github.com/torvalds/linux/blob/master/drivers/pinctrl/meson/pinctrl-meson.c).
The Armbian installation remains a read-only reference.

Upstream U-Boot's Amlogic board guide also documents a BootROM/FIP-based boot
flow and the need for vendor firmware inputs when assembling a bootable image.
Building a Vontar-specific U-Boot image is therefore not just a matter of
adding a defconfig; first establish whether the stock bootloader can launch the
EFI loader, and keep any U-Boot replacement recoverable.

## Video decoder

`drivers/directx/mesonvdec` drives the SM1 VDEC_1 core: H.264, 8-bit 4:2:0, one session at a time. HEVC and VP9 are not
supported. The microcode is `drivers/directx/mesonvdec/fw/g12a_h264.bin` from linux-firmware, installed as
`system32\drivers\meson\vdec\g12a_h264.bin`; it stays a separate file under its own licence. `msmpeg2vdec.dll` uses the
decoder for the Media Foundation H.264 transform.

Check it without a display or a browser:

- `mvdectool file.h264` decodes an Annex-B file through the driver and prints the CRC-32 of the NV12 frames, which must
  equal the one of `ffmpeg -i file.h264 -pix_fmt nv12 -f rawvideo`. `-speed` measures the time without the checksum.
- `mfthwtest file.h264 NUL` does the same through Media Foundation; `-dll path` tests a library that is not installed.

## Implementation plan

### 1. Confirm the board and boot contract

- Record the Vontar X3 hardware revision, RAM and storage configuration, boot
  firmware version, and the exact removable-media boot procedure.
- Determine whether the installed bootloader provides UEFI Boot Services and
  can launch LiberNT's existing `BOOTAA64.EFI`. If it cannot, document the
  firmware prerequisite and evaluate a supported U-Boot EFI build as the boot
  path; do not add a native U-Boot handoff in this port.
- Implemented: add a U-Boot `boot.scr` to the Vontar X3 boot partition to load
  the EFI app and explicit Vontar DTB from USB. The profile can include an
  external, Vontar-compatible `u-boot.ext` via `VONTAR_X3_UBOOT_EXT`. Its
  published Armbian artifact and source recipe are now identified; later,
  pin the recipe and toolchain before considering a bundled build output.
- Capture the handoff description (ACPI or DTB), memory map, framebuffer/GOP
  state, and serial console. Identify the sources for each hardware detail
  before encoding it in the HAL or a driver.

**Exit criteria:** the existing ARM64 EFI application starts on the board and
the required platform description reaches the loader intact.

### 2. Add a Vontar X3 ARM64 board profile

- Add a build profile only for real board-specific configuration, image files,
  or drivers. Keep the generic ARM64 EFI loader and image layout reusable.
- Implemented: `profile_vontar_x3` selects the Meson SD bus package, adds the
  board DTB to the EFI boot partition, and enables the Amlogic USB and Ethernet
  drivers.
  The USB driver option remains independent of the board DTB so another
  compatible G12A/SM1 profile can reuse it. The DTB is kept in the repository
  so builds do not depend on the sibling Armbian inspection directory.
- Select it with `-DROSCONFIG_PROFILE=profile_vontar_x3` when configuring the
  ARM64 build.
- Keep S905X3 and Vontar-specific initialization in platform/HAL extensions and
  device drivers. Do not add board checks to common kernel, memory-manager, or
  architecture-neutral code.
- Reuse existing ARM64 components when their hardware interfaces match; add a
  dedicated driver only for verified unsupported devices.

**Exit criteria:** the profile configures and builds alongside existing ARM64
profiles without changing their behavior. The Vontar X3 profile and its full
disk image now build; the other ARM64 profiles have not been rebuilt as a
cross-profile regression check.

### 3. Bring up the kernel and boot-critical devices

- Verify the EFI-to-kernel transition, memory discovery, exception level,
  interrupt controller, architectural timer, and a board-confirmed UART.
- Bring up the storage path used to load the system and the USB host needed for
  practical recovery and input. Keep diagnostics available over serial.
- Implemented as an initial, unvalidated S905X3 USB2 host milestone:
  `arm64dwc3` enables the SM1 USB power domain, clock and reset, initializes
  the two USB2 PHYs, configures DWC3 host mode, and publishes the DWC3 child to
  `usbxhci`. The USB3 combo PHY and DWC2 peripheral path remain for later work.
- Use the relevant hardware documentation and corroborating firmware or
  upstream-driver evidence for register layouts, interrupts, and device IDs.

**Exit criteria:** repeated physical boots reach the LiberNT kernel with stable
memory, interrupts, timer, serial output, and boot storage.

### 4. Reach the desktop and expand device coverage

- Identify the exact display controller, GPU, Ethernet, audio, Bluetooth, and
  Wi-Fi components on the tested revision.
- Static audit complete: the generic WDDM BasicDisplay fallback is included
  and can consume the loader's UEFI GOP framebuffer. Runtime GOP availability
  and scanout persistence on Vontar X3 remain unverified. The native Amlogic
  VPU OSD1 scanout driver inherits the active firmware display mode; HDMI
  cold-start/modesetting and Mali acceleration remain unimplemented.
- Read-only inventory complete: the reference board has a Mali-G31, BCM4339
  SDIO Wi-Fi, Broadcom Bluetooth, HDMI audio, and RTL8211F Ethernet. Ethernet
  has an initial miniport. BCM4339 Wi-Fi has an initial shared ARM64 miniport
  integration with firmware and board NVRAM in the TV box image. Bluetooth
  now has a Vontar UART/HCI transport source integration. HDMI audio also has a
  source implementation. These features have not been validated on hardware.
- Bring up display output and input required to reach and use the desktop; add
  the other devices individually, recording each as a separate support claim.
- Keep board-specific wiring and firmware requirements in the board profile;
  move code into common ARM64 components only after verifying it on another
  compatible board.

**Exit criteria:** LiberNT reaches a usable desktop on the physical Vontar X3,
and each advertised peripheral has been independently verified on that board.

#### Minimum usable TV-box desktop

The first practical target is intentionally limited to three functions; Mali
3D acceleration, Bluetooth, audio, and video decoding are not prerequisites.

1. **HDMI desktop:** show and keep the LiberNT desktop visible over HDMI. The
   first implementation path is the UEFI GOP framebuffer with BasicDisplay and
   software rendering. This avoids requiring a Mali driver just to display the
   desktop. It remains necessary to confirm that this firmware exposes a usable
   GOP mode and that HDMI scanout survives the EFI-to-kernel handoff. If that
   path fails or cannot provide a usable desktop, implement native Meson VPU/HDMI
   display support; Mali acceleration is a separate follow-up.
2. **Keyboard and touchpad combo:** accept input from the TV-box wireless
   keyboard/touchpad receiver as standard USB HID keyboard and pointer devices.
   The image includes the initial S905X3 USB2 host path and the existing generic
   USB HID, keyboard, and mouse drivers. Neither the host path nor the receiver
   has been tried on this board, and the receiver's descriptors and report
   formats are unknown. The next device-side task is to check enumeration and
   input reports; add receiver-specific support only if it does not expose
   standard HID keyboard and mouse collections. Required desktop interaction is
   typing plus pointer movement and clicks from the touchpad.
3. **Wi-Fi:** connect through the Vontar X3's BCM4339 SDIO radio. The initial
   shared ARM64 driver integration is included in the successful image build.
   Builds that include BCM4339 firmware also require its Broadcom license and
   the board-specific NVRAM. Working support means firmware
   starts, the adapter scans and connects to an access point, and the network
   stack obtains usable connectivity; code integration alone does not count as
   working Wi-Fi.

Until a test device is available, track these as implementation targets rather
than verified capabilities. Validate each function separately on hardware,
then verify that all three work in the same boot.

## Build and validation

Start with `./configure.sh -a arm64` and the existing image targets documented
in `INSTALL.md`. This builds the generic ARM64 EFI loader but does not imply
S905X3 support. Add board-profile build options only with their corresponding
configuration or source inputs.

Hardware validation requires a Vontar X3, a recoverable boot medium, and a
serial console. Record the tested revision, bootloader configuration, EFI
tables, memory map, UART identity, and image layout. Validate each boot stage
and device on the physical board; an ARM64 VM cannot establish S905X3 driver
behavior.

The LLVM runtime build helper finds runtime sources in the toolchain directory
or in the sibling `rosbe/llvm/src/llvm-project` installation. Set
`REACTOS_LLVM_SOURCE` when the source tree lives elsewhere. The successful
image build used the ROSBE Bison 3.8.2 path through the `MESA_BISON` CMake
cache entry because the system Bison is too old for Mesa.

The selected DTB and upstream driver sources provide the initial UART and MMC
addresses used by this bring-up, but neither path has been validated on the
physical board. Confirm remaining S905X3 register addresses, interrupt wiring,
display pipeline, and device identifiers from hardware specifications and
corroborating firmware or upstream-driver evidence before using them in code.
