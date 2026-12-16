#!/usr/bin/env bash
# PROJECT: LiberNT TV box boot media
# LICENSE: GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE: Assemble the RK3318 SD image from the system and bootloader artifacts.
set -euo pipefail

if (($# != 3)); then
	echo "Usage: $0 <tvbox-system-dir> <rk3318-bootloader-dir> <output.img>" >&2
	exit 2
fi
here=$(cd -- "$(dirname -- "$0")" && pwd)
system=$1
bootloader=$2
output=$3
tools="$system/tools"
blobs="$here/blobs"
extlinux="$here/../../../../media/boot/rockchip/h96-max-v11/extlinux.conf"
chain="$bootloader/LiberNT-H96-Max-V11-U-Boot-Chain.uImage"
mkdir -p "$(dirname -- "$output")"
work=$(mktemp -d "${output}.tmp.XXXXXX")
trap 'rm -rf -- "$work"' EXIT

"$tools/utf16le" "$system/rk3318/bcd.inf" "$work/bcd_utf16.inf"
"$tools/mkhive" -h:BCD -u "-d:$work" "$work/bcd_utf16.inf"
python3 "$here/pack-miniloader-uboot.py" "$bootloader/u-boot-dtb.bin" "$work/uboot.img"

"$tools/fatten" "$work/boot.fat" -format 131072 fat LIBERNTBOOT \
	-add "$system/EFI" EFI \
	-add "$work/BCD" EFI/LiberNT/Boot/BCD \
	-mkdir extlinux -add "$extlinux" extlinux/extlinux.conf \
	-mkdir dtb -mkdir dtb/rockchip -add "$blobs/rk3318-box.dtb" dtb/rockchip/rk3318-box.dtb \
	-add "$chain" LiberNT-H96-Max-V11-U-Boot-Chain.uImage

read -r disk_id system_id < <(python3 "$here/verify-sd-image.py" --ids)
basic_data=ebd0a0a2-b9e5-4433-87c0-68b6b72699c7
esp=c12a7328-f81f-11d2-ba4b-00a0c93ec93b
"$tools/mkdiskimg" -gpt -diskid "$disk_id" -o "$work/disk.img" \
	-data "$work/uboot.img" -start 16384 -size 8192 -guid "$basic_data" -name uboot \
	-data "$blobs/trustos.img" -start 24576 -size 8192 -guid "$basic_data" -name trust \
	-partition "$work/boot.fat" -start 32768 -type ef -guid "$esp" -name boot \
	-data "$system/system.ntfs" -start 163840 -type 07 -guid "$basic_data" -id "$system_id" -name LiberNT \
	-raw "$blobs/idbloader.bin" -at 64

python3 "$here/verify-sd-image.py" "$work" "$system" "$blobs" "$extlinux" "$chain"
chmod 644 "$work/disk.img"
mv -f "$work/disk.img" "$output"
echo "Created bootable SD image: $output"
