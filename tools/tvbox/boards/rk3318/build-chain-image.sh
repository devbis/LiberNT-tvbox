#!/bin/sh
set -eu

script_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
project_dir=$(CDPATH= cd -- "$script_dir/../.." && pwd)
uboot_bin=${1:-"$project_dir/build/u-boot-dtb.bin"}
out=${2:-"$project_dir/LiberNT-H96-Max-V11-U-Boot-Chain.uImage"}
mkimage_bin=${MKIMAGE:-"$project_dir/build/tools/mkimage"}

if [ ! -f "$uboot_bin" ]; then
	echo "U-Boot binary not found: $uboot_bin" >&2
	exit 1
fi

"$mkimage_bin" -A arm64 -O linux -T kernel -C none \
	-a 0x00800000 -e 0x00800000 \
	-n "LiberNT H96 Max V11 U-Boot Linux handoff" \
	-d "$uboot_bin" "$out"

echo "Created $out"
echo "Linux-protocol entry: 0x00800000"
echo "Second-stage U-Boot: $uboot_bin"
