#!/usr/bin/env bash
# Build the H96 Max V11 second-stage U-Boot (upstream v2026.04 + the series in
# u-boot-patches/) and the Linux-protocol chain uImage the Rockchip miniloader
# starts. Linux host with an AArch64 GNU cross toolchain (CI: ubuntu-24.04).
#
# Usage: build-uboot.sh <work-dir>
# Output: <work-dir>/build/u-boot-dtb.bin and <work-dir>/LiberNT-H96-Max-V11-U-Boot-Chain.uImage
set -euo pipefail

here=$(cd -- "$(dirname -- "$0")" && pwd)
work=$(mkdir -p "${1:?usage: $0 <work-dir>}" && cd "$1" && pwd)
src="$work/u-boot"
out="$work/build"
tag=v2026.04
cross=${CROSS_COMPILE:-aarch64-linux-gnu-}

if [[ ! -d "$src/.git" ]]; then
	git clone --depth 1 --branch "$tag" https://github.com/u-boot/u-boot.git "$src"
	git -C "$src" -c user.name=ci -c user.email=ci@localhost am --3way "$here"/u-boot-patches/*.patch
fi

make_args=(-C "$src" O="$out" ARCH=arm "CROSS_COMPILE=$cross")
mkdir -p "$out"
if [[ ! -f "$out/.config" ]]; then
	make "${make_args[@]}" rk3318-box_defconfig
	"$src/scripts/config" --file "$out/.config" \
		--enable EFI_LOADER \
		--enable ENV_IS_NOWHERE \
		--enable MISC_INIT_R \
		--enable ROCKCHIP_EFUSE \
		--enable HASH \
		--enable SHA256 \
		--enable CMD_BOOTEFI \
		--enable CMD_BOOTEFI_BOOTMGR \
		--set-str BOOTCOMMAND 'run libernt_efi_boot' \
		--set-str DEFAULT_DEVICE_TREE 'rockchip/rk3318-a95x-z2'
fi
make "${make_args[@]}" olddefconfig
make "${make_args[@]}" -j"$(nproc)" u-boot-dtb.bin tools

MKIMAGE="$out/tools/mkimage" "$here/chainload/build-chain-image.sh" \
	"$out/u-boot-dtb.bin" "$work/LiberNT-H96-Max-V11-U-Boot-Chain.uImage"
echo "Built $out/u-boot-dtb.bin"
