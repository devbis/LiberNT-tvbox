#!/usr/bin/env bash
# PROJECT: LiberNT TV box boot media
# LICENSE: GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE: Build the selected U-Boot chain from the pinned upstream tree.
set -euo pipefail

if (($# != 2)); then
	echo "Usage: $0 {rk3318|vontar-x3|vontar-x4} <output-dir>" >&2
	exit 2
fi
board=$1
here=$(cd -- "$(dirname -- "$0")" && pwd)
case "$board" in
	rk3318) patches=u-boot-patches; defconfig=rk3318-box; binary=u-boot-dtb.bin ;;
	vontar-x3) patches=vontar-x3-patches; defconfig=vontar_x3; binary=u-boot.bin ;;
	vontar-x4) patches=vontar-x4-patches; defconfig=vontar_x4; binary=u-boot.bin ;;
	*) echo "Unknown board: $board" >&2; exit 2 ;;
esac
out=$(mkdir -p "$2" && cd "$2" && pwd)
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
src="$work/u-boot"
build="$work/build"
pin=ece349ade2973e220f524ce59e59711cc919263f
git clone --depth 1 --branch v2026.07 "${UBOOT_REPOSITORY:-https://github.com/u-boot/u-boot.git}" "$src"
if [[ $(git -C "$src" rev-parse HEAD) != "$pin" ]]; then
	echo "Unexpected upstream commit for U-Boot v2026.07" >&2
	exit 1
fi
git -C "$src" -c user.name=CI -c user.email=ci@localhost am "$here/$patches"/*.patch

make_args=(-C "$src" O="$build" ARCH=arm "CROSS_COMPILE=${CROSS_COMPILE:-aarch64-linux-gnu-}")
make "${make_args[@]}" "${defconfig}_defconfig"
if [[ $board == rk3318 ]]; then
	"$src/scripts/config" --file "$build/.config" \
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

if [[ $board != rk3318 ]]; then
	board_source="$src/board/amlogic/$board"
	script="$board_source/chainload/aml_autoscript.cmd"
	if grep -En '^CONFIG_(HW_WATCHDOG|WATCHDOG|WATCHDOG_AUTOSTART|WDT|CMD_WDT)=y|^CONFIG_WDT_.*=y' "$build/.config" ||
		grep -En '(^|[;&[:space:]])(wdt|watchdog|reset)([[:space:];&]|$)' "$board_source/$board.env" "$script" ||
		grep -En 'efi_set_watchdog\([1-9][0-9]*\)' "$src/lib/efi_loader/efi_helper.c"; then
		echo "$board has a watchdog or reset command enabled" >&2
		exit 1
	fi
	for key in EFI_LOADER CMD_BOOTEFI CMD_BLKMAP CMD_FAT CMD_FDT; do
		if ! grep -qx "CONFIG_${key}=y" "$build/.config"; then
			echo "$board requires CONFIG_$key for the RAM ESP handoff" >&2
			exit 1
		fi
	done
	grep -q '^efiboot=.*bootefi ' "$board_source/$board.env"
fi

make "${make_args[@]}" -j"${JOBS:-$(nproc)}" "$binary" tools
mkimage="$build/tools/mkimage"
case "$board" in
	rk3318)
		MKIMAGE="$mkimage" "$here/chainload/build-chain-image.sh" "$build/$binary" \
			"$out/LiberNT-H96-Max-V11-U-Boot-Chain.uImage"
		cp "$build/$binary" "$out/"
		;;
	vontar-x3)
		cp "$build/$binary" "$out/"
		cp "$here/../../media/boot/amlogic/meson-sm1-hk1box-vontar-x3.dtb" "$out/"
		;;
	vontar-x4)
		"$mkimage" -A arm64 -O linux -T kernel -C none -a 0x10000000 -e 0x10000000 \
			-n 'U-Boot S905X4' -d "$build/$binary" "$out/x4-chain.uImage"
		cp "$build/dts/dt.dtb" "$out/vontar-x4.dtb"
		;;
esac
if [[ $board != rk3318 ]]; then
	"$mkimage" -A arm64 -O linux -T script -C none -n "$board chain" -d "$script" "$out/aml_autoscript"
fi
python3 "$here/verify-bootloader.py" "$board" "$out" "$build/u-boot" "$build/$binary"
