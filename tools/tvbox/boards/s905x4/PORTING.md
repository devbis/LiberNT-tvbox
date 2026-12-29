# Vontar X4 (Amlogic S905X4, SC2) port

Bring-up target next to the Vontar X3. The X4 is assumed to be a similar box,
but its SoC is not an S905X3: the S905X4 is the SC2 family, and the SM1 drivers
used by `profile_vontar_x3` do not transfer to it.

## Current support

`profile_vontar_x4` is boot-media only. It packages the board DTB at
`dtb/amlogic/meson-sc2-vontar-x4.dtb` and a U-Boot `boot.scr` that searches USB
partitions for `EFI/BOOT/BOOTAA64.EFI`, loads that DTB and calls `bootefi`.
It enables none of the Meson G12A/SM1 SD, USB, Ethernet, CPU-frequency, display
or Wi-Fi packages. Set `-DVONTAR_X4_UBOOT_EXT=/path/to/u-boot.ext` to include a
second-stage U-Boot. This profile has not run on the box; the USB image below has.

The loader's early UART discovery now also falls back to `/aliases/serial0` when
`/chosen` has no `stdout-path`, and accepts the vendor `amlogic,meson-uart`
compatible string (same FIFO register layout as the G12A UART).

## USB image on the shared TV box system

The USB image takes the shared `profile_tvbox` system. The second-stage U-Boot hands over
`media/boot/amlogic/vontar-x4/vontar-x4.dtb`, not its own control tree, which has one CPU and no
interrupts. After changing the source, compile it and commit both files:

    dtc -I dts -O dtb -o vontar-x4.dtb vontar-x4.dts

The tree enables the USB host, the SDIO slot of the Wi-Fi radio, Bluetooth, Ethernet, the display, the GPU, the
temperature sensors, the infrared receiver, HDMI sound and the RNG. SD card and eMMC are described but `disabled`, so
LiberNT does not touch the eMMC. The clock numbers are those of the vendor tree.

`sdk/lib/drivers/mesonsc2` switches on clocks, resets and power domains named by a node:

- Clock gates are in `0xfe000044` and `0xfe000048`, one bit per clock.
- Resets: a write to `0xfe002000` pulses a line, a set bit in `0xfe002040` releases it.
- Power domains belong to the secure monitor: SMC `0x82000093` switches a domain, `0x82000095` returns
  zero when it is on. USB is domain 6 and Ethernet is domain 9.

`arm64dwc3` starts the two USB2 PHYs and the DWC3 core (`sc2usb.c`) and sets the frame length of the
wrapper (`0xfe03a084` bits 24:19 to `0x20`), as the vendor kernel and boot loader do.

The vendor U-Boot loads `esp.img` and the second-stage U-Boot into RAM. The boot manager then reads the
NTFS partition from the stick through the second stage, so that U-Boot must be able to read the stick.
On the last run it could not: the first 512-byte bulk read failed. Since patch 0083 it sets the frame
length too, and `run efiboot` starts USB and test-reads 8 sectors, which prints `8 blocks read: OK` when
reads work.

First boot to the desktop: 2026-12-27, from a stick in the USB 3.0 socket. Four CPUs, 1920x1080 on the basic
display driver with software rendering, USB keyboard and mouse. The first boot sets the system up and takes about
40 seconds to show the desktop.

### USB port reset

Earlier runs stopped with `0x7B`: the hub driver saw the stick, but the port reset timed out and the port ignored
every register write. Two changes in `sc2usb.c` went in together and fixed it; which one matters is not known:

- `USB_R1` bit 16 (`0xfe03a084`) switched off the USB3 port, whose PHY had no driver then. The X3 path does the same.
- `Sc2UsbResetCore` resets the DWC3 core together with its PHYs before the xHCI driver starts. U-Boot does the same.

### USB 3.0

`sc2usb.c` starts the USB3 PHY (`0xfe02a000`) as the vendor `phy-aml-new-usb3-v2.c` does: the 100 MHz reference PLL that
PCIe shares (`0xfe008140`), the wrapper registers `USB_R1` to `USB_R3`, then five lane registers over the internal bus of
the PHY. When the PLL does not lock or the lane does not answer, bit 16 of `USB_R1` keeps the port off and USB2 goes on.
Host test `mesonsc2.usb` covers both cases.

Checked on the box: the boot stick enumerates at SuperSpeed. It reads at 24 MB/s, and at 35 MB/s in Android.

**Install the driver before the device tree.** An `arm64dwc3.sys` from before this change refuses a `phys` list with
three entries, and the system stops with `0x7B`.

### Bluetooth

The radio hangs on `uart_E` (`0xfe080000`, clock `0x11f`, GPIOX_12 to 15 function 1); GPIOX_17 (67) powers it.
`mesonuart` binds to the UART node and `brcmbtuart` drives the port, with the firmware of the X3. Host test
`bluetooth.brcm_board`. Checked on the box: the radio starts at 2 Mbaud and a search for devices ends without an error.
Pairing and sound were not tested.

### Ethernet

The PHY is an external gigabit RTL8211F (ID `001c.c916`) on RGMII at MDIO address 0, reset by GPIOZ_15 (85). The
internal PHY `0180.3301` is not used. `mesong12dwmac` picks the pins and clocks by the device tree; the receive delay of
1600 ps is the vendor `cali_val` `0x80000`. Host test `mesong12dwmac.board`.

The efuse of the box holds no MAC address (its first 256 bytes read as zero); Android gets one from the vendor boot
loader. The driver makes a locally administered address from the serial number of the SoC (SMC `0x82000044`), so it is
stable but not the one Android uses.

Checked on the box: the driver starts and finds the PHY. No cable was connected, so the link and traffic are not tested.

### Wi-Fi

Works since 2026-12-27: the radio starts, joins a WPA2 network and gets an address by DHCP. Speed and long runs are
not tested. `drivers/bus/sd/meson.c` knows the SC2 pins, clocks and the 32 kHz clock of the radio
(PWM_E on GPIOX_16), and host test `sdbus.meson_platform` checks every register it writes.

The input clock register of SD and SDIO is `0xfe00016c`: the vendor clock driver and mainline Linux for the S4 use it.
The vendor device tree names `0xfe000164`, which the vendor `sc2.h` calls the Ethernet clock, and so does our U-Boot
clock driver. On the box `0xfe00016c` reads `0x00800080` (both gates on) and `0xfe000164` reads zero.

The SDIO controller answers only at its first register (`SD_EMMC_CLOCK`) until a divider is written there. Any other
access hangs the CPU, and the system stops with `0x101` ten seconds later. Linux and U-Boot write that register first.

The radio is the BCM4339 of the X3 with another power calibration. `cyw43455` loads
`brcmfmac4339-sdio.vontar-x4.txt` when the device tree says `vontar,x4`. The file is `blobs/nvram_4339.txt`, copied
from `/vendor/etc/wifi/6335/nvram_ap6335.txt` of the box, without its fixed MAC address and with `ccode=XS`,
`regrev=0` as Android's `config.txt` sets them. The firmware is the one of the X3.

### eMMC

`sdbus` knows the eMMC controller (`0xfe08c000`). The node is `disabled`, so LiberNT does not touch the eMMC. With the
node enabled and `read-only`, the box reads the card (122142720 sectors, 8 bits) without errors. Writing was never tried.
Host test `sdbus.meson_platform` checks the registers, the sampling, the read path and the read-only guard.

Random reads of 1 MiB on the box, 30 seconds each, no errors and the same data in every mode:

| Bus | Through a copy | Straight into the caller's memory |
|---|---|---|
| 50 MHz | 26.8 MB/s | not measured |
| HS200, 143 MHz | 41.5 MB/s | not measured |
| HS400, 125 MHz | 44.7 MB/s | 105.9 MB/s |

One of the first starts with the eMMC enabled hung after 2.3 seconds. The cause is unknown; it has not happened again.

- Android's eMMC has neither an MBR nor a GPT; its partitions are known only to the vendor kernel. The disk therefore
  gets no drive letter in LiberNT. Do not let LiberNT initialise it.

- Gate bit 26 of `0xfe000044`, input clock `0xfe000168`, pins GPIOB_0-8, 10 and 13, from the vendor `sc2.c` and
  `pinctrl-meson-sc2.c`. The vendor tree has no reset line, so the driver starts the card with CMD0.
- The vendor boot loader reads the eMMC at high speed and may leave its sampling delays. The driver clears them
  (`0x04`, `0x08`, `0x0c`, `0x38`), as the vendor `meson_mmc_check_resampling` does.
- The bus runs with 8 bits at 50 MHz. As in the vendor driver, sampling at this speed goes through `0x0c` (bit 13,
  delay 0). The driver then reads known blocks and goes back to 25 MHz if that fails.
- `mmc-hs200-1_8v` and `mmc-hs400-1_8v` in the node allow the fast modes. HS200 runs at 143 MHz and HS400 at
  125 MHz with two transfers per clock: both divide the fixed 1 GHz clock, while the vendor uses a PLL at 1152 MHz.
- On this eMMC the card writes straight into the memory of the caller, one descriptor per contiguous piece. The driver
  copies through its own buffer when a block crosses a page, when a page lies above 4 GiB, and for writes. The X3 always
  copies.
- If the search for the delays fails, the driver goes from HS400 to HS200 and then to 50 MHz. It does not search again
  when reads start to fail later.
- `tx_delay` and the 150 MHz limit are from the vendor tree. The other HS400 settings follow the vendor driver.
- The tree of the X3 names `mmc-hs200-1_8v` too. The driver ignores it there, because nobody has tried it.
- **`read-only` in the node protects Android and the boot loader.** With it the driver sends only commands that read, and
  CMD6 only for bus width and timing, which the next reset undoes. The disk reports itself write-protected.

To try it, change `status` to `okay`, keep `read-only`, and build the DTB again. The node must stay `read-only` until
the owner of the box agrees to writes.

### GPU

The GPU is the Mali-G31 of the X3 (Android reports ID `0x7093`, one core), so `mali_g31` drives it. The
driver picks the SC2 registers when the root of the tree says `amlogic,sc2`; host test `mali-g31.soc_power` checks them.

- Clock: `0xfe00015c`, with the bits and parents of the X3 (vendor `sc2.c`). Bus gate: `0xfe000044` bit 6.
- Reset: line 34 (`0xfe002044` bit 2, mask `0xfe002084`), pulsed as in the vendor GPU driver. Line 33 is the GPU bus.
- There is no power domain to switch: the vendor driver says these SoCs feed the GPU from `vdd_ee`, which stays on.

The GPU composes the desktop: `mali_g31.inf` sets `ComposeOnRenderAdapter=1` under
`HKLM\SOFTWARE\Microsoft\Windows\DWM` for the X4, and `mesonsm1vpu` shows a copy of every frame. Checked on the box: the driver starts, the log says `compositor initialized on Arm Mali-G31 GPU`, and
window frames, shadows and transparency are drawn correctly. For that check the value was set by hand; the INF has not
installed it on the box yet. Speed and long runs were not measured.

### Display

`mesonsm1vpu`, the display driver of the X3, drives the X4 too; `Msm1Socs` in `hdmi_meson.c` holds the differences. Host
tests `mesonsm1vpu.board` and `mesonsm1vpu.hdmi_signal`.

- The VPU is at `0xff000000`, size `0x40000`. **The vendor tree also names `0xff900000`, which belongs to another chip:
  a read there hangs the CPU.**
- The HDMI transmitter is at `0xfe300000`, its PHY at `0xfe008200`, the canvas table at `0xfe036048`. A read of the
  transmitter without its clock (`0x12f`, `0xfe00004c` bit 4) hangs the CPU as well.
- The driver keeps the mode of the boot loader at start. The loader leaves the 1882x1060 overscan area of Android in the
  VPP registers; the driver takes the size from the encoder and corrects them.
- 1920x1080 and 1280x720 at 60 Hz can be selected when the EDID names them. Checked on the box in both
  directions. The video clocks are at `0xfe0000c0`-`0xfe0000e4`, the HDMI PLL at `0xfe0081c0`; `HdmiSc2Registers` maps them to the
  registers of the X3. The values are those of the vendor `hw_sc2.c` and `hw_clk.c`. The transmitter is not reset, and
  when the PLL does not lock, the driver puts the old setting back. A change from a 4K mode of the loader is not
  handled: nothing turns off the scrambling of 4K at 60 Hz.
- With the display off the PHY control register holds `0x000b4242`, as in the vendor `hdmitx_phy_bandgap_en_sc2`. With
  zero there no program started any more. The USB3 port of the boot stick may share that supply; this is a guess.

Checked on the box: 1920x1080 at 60 Hz on a TV, the EDID, and the TV reports no signal after the display timeout. After
a mouse move the log and a screenshot show the desktop again; nobody has looked at the TV at that moment.

When the driver is installed for the first time, it may start only after the next restart.

### CPU frequency and temperature

`mesonsm1cpufreq` and `mesonddrthermal`, the drivers of the X3, know the X4 too; host test `mesonsm1cpufreq.board`. The
operating points, the regulator and the temperature limits come from the vendor device tree, the calls from its kernel.

- The secure monitor owns the CPU clock and `sys_pll`: SMC `0x8200009b` reads and switches the clock, `0x8200009a` starts
  the PLL. The driver checks every step by reading the clock or the PLL at `0xfe008000` back.
- 1000 MHz comes from the fixed PLL, 1200 to 2004 MHz from `sys_pll`. The CPU leaves `sys_pll` before it changes.
- The cluster logic must not follow the CPU above 1200 MHz. The loader gives it a clock of its own (`gp1_pll`), which
  stays; if it follows the CPU, the driver gives it 1000 MHz.
- The CPU voltage is channel J of the PWM at `0xfe060000`; its registers hold each count minus one.
- Sensors: CPU `0xfe020000`, memory `0xfe022000`, calibration `0xfe010328` and `0xfe010370`, clock `0x8c`.
- Limits: 1608 MHz from 85 C, 1200 MHz from 95 C, 1000 MHz from 100 C; the vendor calls 105 C critical.

The driver changes nothing when the clock, the voltage or the sensor is not as expected, and logs what it found
(`SC2 clocks:`).

Checked on the box: the loader leaves 1512 MHz at 939 mV, then the clock changes between 1000 and 2004 MHz with the load.
After two minutes of load on all four cores the memory sensor showed 78 C, below the first limit. Slowing down when hot
is checked in the host test only.

### HDMI sound

`mesonsm1hdmi`, the sound driver of the X3, drives the X4 too; `MesonAudioSc2` in `audiopath.c` holds the differences. Host
test `audio.meson_path`. The registers come from the vendor `auge` driver.

- The audio blocks are at `0xfe330000`, behind clock `0x119` and power domain 10. The path is FRDDR_A, TDMOUT_B, TOHDMITX.
- The master clock is MPLL2 (`0xfe008194`) at 294.912 MHz, for 48 kHz.
- The cable is detected in the top registers of the HDMI transmitter (`0xfe308038`), as in the display driver. The status
  register of the X3 (`0x3004`) does not report it here, and Windows programs then see no sound device.

- The boot loader leaves the sound of the HDMI transmitter off. The driver switches on the clocks in `0xfe308004` bits 2
  and 3 and the packets in `0x10e3` bits 0 and 3, and selects I2S in `0x3100` bit 5, as the vendor `audio_mute_op` does.
  Without this a program plays at the right rate and the TV stays silent.
- The I2S clock phases (`AUDIO_MST_B_SCLK_CTRL1` = `0x23`, bit 28 of the TDMOUT_B clock) and the FIFO (1 KiB, refill at
  half, urgent bit) are those of `aml_tdm_set_format` and `aml_frddr_set_fifos`. They differ from the X3. With the
  phases of the X3 the tone and the system sounds came out as noise.
- The audio infoframe must not name a rate (`0x1026` = 0). The value of the X3, `0x0d`, means 96 kHz in this register.
- The driver clears the validity bits (`0x1065`), as `set_aud_chnls` does: the vendor setup of the transmitter writes
  `0x11`, which marks both channels as invalid. Channel status `0x106e` is `0x02`. Android on the box has the same values.
- Before every start the FIFO and TDMOUT_B are reset (`0x28` bits 9 and 13), and the output is connected after the DMA
  runs, as in `aml_tdm_prepare` and `aml_frddr_enable`.
- **The driver allocates the sample buffer uncached itself.** The pages of the port driver are cached, and the memory
  manager keeps that for every later view, so the DMA played old samples where the new ones were still in the CPU cache.
  A tone that repeats exactly with the buffer was clean, another one rattled.
- 100% of the volume is -30 dB, as in `rk3328hdmi`.

Checked on the box: tones and the system sounds are clean on a TV, and a tone plays at 48.0 kHz by the position of the
hardware.

### Infrared receiver and RNG

- `mesonir`: receiver `0xfe084040`, clock `0x118`, GPIOD_5 function 1. The key tables are those of the vendor tree. Host
  tests `mesonir.board` and `mesonir.nec_decoder`. On the box the driver starts; no button was pressed yet.
- `mesonrng`: `0xfe440788`. Each word is asked for with bit 31 of the first register, as in the vendor driver. Host test
  `mesonrng.read`. On the box the driver starts.

### Screen in the boot loader

The LiberNT loader and kernel draw 32-bit pixels only, and the vendor U-Boot opens the screen with 16.
Patch 0084 makes `aml_autoscript` set `display_bpp=32` and `display_color_index=32` (`COLOR_INDEX_32_ARGB`
of the vendor `color.h`) before `osd open`, and describes the framebuffer as `x8r8g8b8` with 7680-byte rows.

### Logs without a UART

`assemble-usb-image.sh` with `VONTAR_X4_DEBUG=1` starts the kernel with debug text on the screen
(`DEBUGPORT=SCREEN`) and in memory (`DEBUGPORT=RAM:0x8420000:0x40000`). `KDREBOOT=60` restarts a stopped system
after a minute. The workflow builds without these options.

The memory is the console part of the vendor kernel's `ramoops` area (`0x08400000`, 1 MiB: 128 KiB of
dumps, then 256 KiB of console). Android shows it after the restart, no root needed:

    adb shell cat /sys/fs/pstore/console-ramoops-0

The text survives a restart but not a power cut. Do not start anything between the crash and Android, and
read it on the first Android start: the next one shows Android's own log. The DRAM is scrambled, and the
key survives a restart only when bit 0 of `0xfe02e030` is set; patch 0084 sets it. Works with LiberNT, but
not every time: 3 of the first 9 runs left no log.

### Write the stick and start from it

The stick can stay in the box. Android needs `adb` over the network and `su`; `/dev/block/sda` is the stick and
`mmcblk*` is the eMMC, which must not be written. Ask before writing and before restarting.

1. Check the vendor and size in `/sys/block/sda`, then unmount both volumes with `sm unmount public:8,1` and
   `sm unmount public:8,2`.
2. `gzip -1 -c image | adb shell -T 'gzip -dc | su 0 dd of=/dev/block/sda bs=1048576 conv=fsync'`
3. Read the same number of MiB back and compare the MD5 before Android writes to the stick again.
4. `adb reboot update` starts from the stick. A plain restart starts Android.

Single files can be replaced on the mounted volumes instead: drivers under `Windows/system32/drivers` on the NTFS volume,
and `esp.img`, which holds the device tree, on the FAT volume. Keep the old copy, call `sync`, compare the MD5 and unmount
both volumes before the restart.

## Device tree source

`../vontar-x4/vendor-dump/vendor-fdt.dtb` is the original blob, read as root from `/sys/firmware/fdt` of the vendor
Android (kernel 5.4.125); `vendor-fdt.dts` is its decompiled form. It carries no labels and it does hold the serial
number and MAC addresses of the box, so do not publish it.

Facts read from the tree and the running Android system:

- Four Cortex-A55, GICv2 (`arm,cortex-a15-gic` at `0xfff01000`), PSCI 0.2,
  armv8 timer, about 3.8 GB RAM.
- Console: `serial0` -> `/soc/apb4@fe000000/serial@7a000` (`0xfe07a000`), kernel
  command line `console=ttyS0,921600`; `/chosen` has no `stdout-path`.
- MMC (all `amlogic,meson-axg-mmc`): `sdio@fe088000` carries the Wi-Fi radio,
  `sd@fe08a000` is the card slot, `mmc@fe08c000` is the eMMC and Android's boot
  device.
- Wi-Fi/BT: SDIO `02d0:4339` (BCM4339, vendor `dhd` driver); the same radio as
  the X3.
- Ethernet: `amlogic,meson-axg-dwmac` at `0xfdc00000`, PHY RTL8211F on RGMII.
- USB: `amlogic,meson-g12a-dwc3` at `0xfde00000` with `amlogic-new-usb2-v2` and
  `usb3-v2` PHYs at `0xfe03a000`/`0xfe03a080`.
- Display: `meson-sc2-vpu` at `0xff000000`, `amhdmitx-sc2`; the firmware boots
  in 1080p60, 8-bit 4:4:4.

## Open questions

- Whether the stock U-Boot has `usb start` and `bootefi`; likely a vendor U-Boot
  without EFI, in which case a second-stage `u-boot.ext` built for SC2 is needed.
  Confirm over UART (921600 baud).
- Whether `kernel_addr_r`/`fdt_addr_r` exist there. `boot.cmd` sets 0x08000000
  and 0x0a000000 only when they are empty; neither is verified.
- The SD card slot needs its pins in the device tree before the driver can run. The eMMC was only read, see above.

## boot.scr format note

The previously committed `vontar-x3/boot.scr` had no `0x27051956` image magic,
a zero header CRC and no terminating zero in the size table, so U-Boot would
reject it as a script image. Both X3 and X4 scripts are now generated in the
legacy image format (header CRC, data CRC, `[size][0]` table), checked against
`boot/image.c` in the sibling `u-boot` tree. Regenerate with
`mkimage -A arm64 -T script -C none -n "<name>" -d boot.cmd boot.scr` when
`mkimage` is available.
