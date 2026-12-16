#!/usr/bin/env bash
# PROJECT: LiberNT TV box boot media
# LICENSE: GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE: Assemble the Vontar X3 USB image from the shared system and S905X3 bootloader.
set -euo pipefail

if (($# != 3)); then
	echo "Usage: $0 <tvbox-system-dir> <s905x3-bootloader-dir> <output.img>" >&2
	exit 2
fi
here=$(cd -- "$(dirname -- "$0")" && pwd)
system=$1
bootloader=$2
output=$3
tools="$system/tools"
dtb=meson-sm1-hk1box-vontar-x3.dtb
mkdir -p "$(dirname -- "$output")"
work=$(mktemp -d "${output}.tmp.XXXXXX")
trap 'rm -rf -- "$work"' EXIT

"$tools/utf16le" "$system/s905x3/bcd.inf" "$work/bcd_utf16.inf"
"$tools/mkhive" -h:BCD -u "-d:$work" "$work/bcd_utf16.inf"

# The second stage maps exactly 0x8000 sectors at 0x30000000.
"$tools/fatten" "$work/esp.img" -format 32768 fat LIBERNTBOOT \
	-add "$system/EFI" EFI -add "$work/BCD" EFI/LiberNT/Boot/BCD \
	-mkdir dtb -mkdir dtb/amlogic -add "$bootloader/$dtb" "dtb/amlogic/$dtb"
"$tools/fatten" "$work/boot.fat" -format 131072 fat32 X3BOOT \
	-add "$bootloader/aml_autoscript" aml_autoscript \
	-add "$bootloader/u-boot.bin" u-boot.bin -add "$work/esp.img" esp.img
"$tools/mkdiskimg" -signature "$(cat "$system/s905x3/signature")" -o "$work/disk.img" \
	-partition "$work/boot.fat" -start 2048 -type 0c \
	-data "$system/system.ntfs" -start 163840 -type 07

python3 "$here/verify-usb-image.py" "$work" "$system" "$bootloader"
chmod 644 "$work/disk.img"
mv -f "$work/disk.img" "$output"
