#!/usr/bin/env bash
# PROJECT: LiberNT TV box boot media
# LICENSE: GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE: Assemble the Vontar X4 USB image from the shared system and S905X4 bootloader.
set -euo pipefail

if (($# != 3)); then
	echo "Usage: $0 <tvbox-system-dir> <s905x4-bootloader-dir> <output.img>" >&2
	exit 2
fi
here=$(cd -- "$(dirname -- "$0")" && pwd)
system=$1
bootloader=$2
output=$3
tools="$system/tools"
dtb=vontar-x4.dtb
mkdir -p "$(dirname -- "$output")"
work=$(mktemp -d "${output}.tmp.XXXXXX")
trap 'rm -rf -- "$work"' EXIT

cp "$system/s905x3/bcd.inf" "$work/bcd.inf"
# The box has no UART: VONTAR_X4_DEBUG=1 shows the kernel log on the screen and keeps it in memory for Android (PORTING.md)
if [[ ${VONTAR_X4_DEBUG:-0} != 0 ]]; then
	options='KDWATCHDOG=0 DEBUG DEBUGPORT=RAM:0x8420000:0x40000 DEBUGPORT=SCREEN SYNCLOG SOS KDREBOOT=60'
	sed "s/\"KDWATCHDOG=0\"/\"$options\"/" "$system/s905x3/bcd.inf" > "$work/bcd.inf"
	[[ $(grep -cF "\"$options\"" "$work/bcd.inf") == 1 ]] || { echo "Could not set the debug options" >&2; exit 1; }
fi
"$tools/utf16le" "$work/bcd.inf" "$work/bcd_utf16.inf"
"$tools/mkhive" -h:BCD -u "-d:$work" "$work/bcd_utf16.inf"

# Both Vontar boards use the disk signature and NTFS offset exported under s905x3.
# The second stage maps exactly 0x8000 sectors at 0x30000000.
"$tools/fatten" "$work/esp.img" -format 32768 fat LIBERNTBOOT \
	-add "$system/EFI" EFI -add "$work/BCD" EFI/LiberNT/Boot/BCD \
	-mkdir dtb -mkdir dtb/amlogic -add "$bootloader/$dtb" "dtb/amlogic/$dtb"
"$tools/fatten" "$work/boot.fat" -format 131072 fat32 X4BOOT \
	-add "$bootloader/aml_autoscript" aml_autoscript \
	-add "$bootloader/x4-chain.uImage" x4-chain.uImage -add "$work/esp.img" esp.img
"$tools/mkdiskimg" -signature "$(cat "$system/s905x3/signature")" -o "$work/disk.img" \
	-partition "$work/boot.fat" -start 2048 -type 0c \
	-data "$system/system.ntfs" -start 163840 -type 07

python3 "$here/verify-usb-image.py" "$work" "$system" "$bootloader"
chmod 644 "$work/disk.img"
mv -f "$work/disk.img" "$output"
