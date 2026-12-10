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
second-stage U-Boot. Nothing here has run on the box.

The loader's early UART discovery now also falls back to `/aliases/serial0` when
`/chosen` has no `stdout-path`, and accepts the vendor `amlogic,meson-uart`
compatible string (same FIFO register layout as the G12A UART).

## Device tree source

`../vontar-x4/selected.dts` was produced from `/proc/device-tree` on a running
unit over `adb` (no root; `/sys/firmware/fdt` is root-only). It is a vendor
Android tree (kernel 5.4.125), not a mainline one, converted from the
file-per-property view, so `selected-rebuilt.dtb` carries no labels and may
differ byte-for-byte from the tree U-Boot passes. Capture the original blob with
root before relying on it for a final image.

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
- Ethernet: `amlogic,meson-axg-dwmac` at `0xfdc00000`, PHY ID `0180.3301`.
- USB: `amlogic,meson-g12a-dwc3` at `0xfde00000` with `amlogic-new-usb2-v2` and
  `usb3-v2` PHYs at `0xfe03a000`/`0xfe03a080`.
- Display: `meson-sc2-vpu` at `0xff900000`, `amhdmitx-sc2`; the firmware boots
  in 1080p60, 8-bit 4:4:4.

## Open questions

- Whether the stock U-Boot has `usb start` and `bootefi`; likely a vendor U-Boot
  without EFI, in which case a second-stage `u-boot.ext` built for SC2 is needed.
  Confirm over UART (921600 baud).
- Whether `kernel_addr_r`/`fdt_addr_r` exist there. `boot.cmd` sets 0x08000000
  and 0x0a000000 only when they are empty; neither is verified.
- Every SoC peripheral driver (SD/eMMC, USB glue and PHY, Ethernet glue, VPU/HDMI,
  CPU frequency) needs SC2 clock, reset and pinctrl support before it can run.
  The existing Meson SD backend maps G12A clock and reset providers and will
  refuse to attach here.

## boot.scr format note

The previously committed `vontar-x3/boot.scr` had no `0x27051956` image magic,
a zero header CRC and no terminating zero in the size table, so U-Boot would
reject it as a script image. Both X3 and X4 scripts are now generated in the
legacy image format (header CRC, data CRC, `[size][0]` table), checked against
`boot/image.c` in the sibling `u-boot` tree. Regenerate with
`mkimage -A arm64 -T script -C none -n "<name>" -d boot.cmd boot.scr` when
`mkimage` is available.
