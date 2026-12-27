# TV box build artifacts

The [TV box workflow](../../.github/workflows/tvbox.yml) builds the ARM64 system once
with the shared TV box profile and the Mali-450 Mesa feed. It builds three U-Boot artifacts in
parallel. Separate jobs assemble the RK3318 SD image and the S905X3 and S905X4 USB images from the same system.

| Artifact | Contents |
| --- | --- |
| tvbox-system | system.ntfs formatted for an 80 MiB start, ARM64 EFI Boot Manager binaries, and the inputs and host tools for generating board-specific BCD stores and disk images |
| bootloader-rk3318 | u-boot-dtb.bin and LiberNT-H96-Max-V11-U-Boot-Chain.uImage |
| bootloader-s905x3 | u-boot.bin, aml_autoscript, and the X3 handoff DTB |
| bootloader-s905x4 | x4-chain.uImage, aml_autoscript, and the X4 handoff DTB |
| LiberNT-H96-Max-V11-SD | Verified RK3318 SD image compressed with xz |
| LiberNT-Vontar-X3-USB | Experimental S905X3 USB disk image compressed with xz |
| LiberNT-Vontar-X4-USB | Early S905X4 USB disk image compressed with xz |

The workflow defaults to release. Manual runs also offer debug. Set H96_MESA_FEED_URL and
H96_MESA_FEED_BRANCH to override the default Mesa feed.

## Local build

Configure LiberNT for ARM64 with `LNTCONFIG_PROFILE=profile_tvbox`,
`TVBOX_SYSTEM_ONLY=ON`, and `BRCM4334_NVRAM` pointing to `boards/rk3318/blobs/nvram_4334.txt`.
Use the workflow's Mesa feed with `MESA_GALLIUM_FROM_SOURCE=ON` and build `submodules`
before building `tvbox-system`. The export builds Mesa before collecting the partition's
files. The output is in the build tree's `tvbox-system/`.

On Linux, build the selected U-Boot chain with `build-uboot.sh <soc> <output-dir>`.
The script clones and checks U-Boot v2026.07 at
`ece349ade2973e220f524ce59e59711cc919263f` and applies `boards/<soc>/u-boot-patches/*.patch` in order.
Use `rk3318` for H96 Max V11, `s905x3` for Vontar X3 and `s905x4` for Vontar X4.
The U-Boot defconfigs and DTB filenames identify the supported boards.

Run `boards/rk3318/assemble-sd-image.sh <tvbox-system-dir> <rk3318-bootloader-dir> <output.img>` to
assemble and verify the RK3318 image. The fixed GPT layout includes the Multitool IDB
at LBA 64, U-Boot at LBA 16384, trust at LBA 24576, and the board's EFI partition at
LBA 32768. The BCD is generated from LiberNT's standard GPT BCD template. The
assembler writes the same NTFS bytes exported by the system build.

Run `boards/s905x3/assemble-usb-image.sh <tvbox-system-dir> <s905x3-bootloader-dir> <output.img>`
to assemble and verify the X3 image. The active FAT32 partition starts at LBA 2048
and contains `aml_autoscript`, `u-boot.bin` and `esp.img`. The BCD identifies the
shared NTFS volume by MBR signature and byte offset (80 MiB).

Run `boards/s905x4/assemble-usb-image.sh <tvbox-system-dir> <s905x4-bootloader-dir> <output.img>`
for the X4 image. It has the same layout with `x4-chain.uImage` in place of `u-boot.bin`. Set
`VONTAR_X4_DEBUG=1` to show the kernel log on the screen and keep it in memory (see `boards/s905x4/PORTING.md`).

## Writing a release image

Automatic prereleases use `tvbox-<build-type>-<UTC date>-<short SHA>` tags.
Only tags matching `tvbox-*` trigger a release on tag push.
Check the compressed file against its entry in the release's `SHA256SUMS`.
Decompress the selected `.img.xz` file and write the resulting `.img` to the entire
target drive. This erases its contents. For H96, use a microSD card and insert
it before powering on. For X3, use a USB drive.
Insert the drive into the USB 3 port and hold reset in the AV jack while powering on
to trigger the vendor update mode. For X4, use a USB drive and run `adb reboot update` from Android.

## Choosing the system to boot

`tvboot.cfg` and `tvboot.next` on the boot media select the default system and the next one.
See [BOOTMODE.md](BOOTMODE.md).

## Vontar EFI handoff

The vendor scripts load a 16 MiB `esp.img` at `0x30000000`. The RAM ESP needs
`EFI/BOOT/BOOTAA64.EFI`, the board's BCD under `EFI/LiberNT/Boot/BCD`, and the
handoff DTB under `dtb/amlogic/`. Use the DTB filename from the bootloader artifact.
Both boards run `efiboot` by default.

Hardware acceptance covers an H96 cold boot from SD and a Vontar EFI handoff with
more than ten minutes of uptime on each board. On X3, verify that the BCD resolves the system partition from the RAM
ESP and repeat the uptime check in LiberNT.
