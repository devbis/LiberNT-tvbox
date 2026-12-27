#!/usr/bin/env bash
# PROJECT: LiberNT TV box boot media
# LICENSE: GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE: Build the selected U-Boot chain from the pinned upstream tree.
set -euo pipefail

if (($# != 2)); then
	echo "Usage: $0 {rk3318|s905x3|s905x4} <output-dir>" >&2
	exit 2
fi
soc=$1
here=$(cd -- "$(dirname -- "$0")" && pwd)
case "$soc" in
	rk3318)
		defconfig=rk3318-box
		binary=u-boot-dtb.bin
		;;
	s905x3|s905x4)
		board="vontar-${soc#s905}"
		defconfig=${board//-/_}
		binary=u-boot.bin
		;;
	*)
		echo "Unknown SoC: $soc" >&2
		exit 2
		;;
esac
platform="$here/boards/$soc"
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
git -C "$src" -c user.name=CI -c user.email=ci@localhost am "$platform/u-boot-patches"/*.patch

make_args=(-C "$src" O="$build" ARCH=arm "CROSS_COMPILE=${CROSS_COMPILE:-aarch64-linux-gnu-}")
make "${make_args[@]}" "${defconfig}_defconfig"
if [[ $soc == rk3318 ]]; then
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
elif [[ $soc == s905x4 ]]; then
	# The defconfig stops at a USB test prompt
	"$src/scripts/config" --file "$build/.config" --enable USE_BOOTCOMMAND --set-str BOOTCOMMAND 'run efiboot'
fi
make "${make_args[@]}" olddefconfig

if [[ $soc != rk3318 ]]; then
	board_source="$src/board/amlogic/$board"
	script="$board_source/chainload/aml_autoscript.cmd"
	if grep -En '^CONFIG_(HW_WATCHDOG|WATCHDOG|WATCHDOG_AUTOSTART|WDT|CMD_WDT)=y|^CONFIG_WDT_.*=y' "$build/.config" ||
		grep -En '(^|[;&[:space:]])(wdt|watchdog|reset)([[:space:];&]|$)' "$board_source/$board.env" "$script" ||
		grep -En 'efi_set_watchdog\([1-9][0-9]*\)' "$src/lib/efi_loader/efi_helper.c"; then
		echo "$soc has a watchdog or reset command enabled" >&2
		exit 1
	fi
	for key in EFI_LOADER CMD_BOOTEFI CMD_BLKMAP CMD_FAT CMD_FDT; do
		if ! grep -qx "CONFIG_${key}=y" "$build/.config"; then
			echo "$soc requires CONFIG_$key for the RAM ESP handoff" >&2
			exit 1
		fi
	done
	grep -q '^efi[a-z_]*=.*bootefi ' "$board_source/$board.env"
fi
if [[ $soc == s905x4 ]]; then
	grep -qx 'CONFIG_BOOTCOMMAND="run efiboot"' "$build/.config"
fi

make "${make_args[@]}" -j"${JOBS:-$(nproc)}" "$binary" tools
mkimage="$build/tools/mkimage"
case "$soc" in
	rk3318)
		MKIMAGE="$mkimage" "$platform/build-chain-image.sh" "$build/$binary" \
			"$out/LiberNT-H96-Max-V11-U-Boot-Chain.uImage"
		cp "$build/$binary" "$out/"
		;;
	s905x3)
		cp "$build/$binary" "$out/"
		cp "$here/../../media/boot/amlogic/meson-sm1-hk1box-vontar-x3.dtb" "$out/"
		;;
	s905x4)
		"$mkimage" -A arm64 -O linux -T kernel -C none -a 0x10000000 -e 0x10000000 \
			-n 'U-Boot S905X4' -d "$build/$binary" "$out/x4-chain.uImage"
		cp "$here/../../media/boot/amlogic/vontar-x4/vontar-x4.dtb" "$out/vontar-x4.dtb"
		;;
esac
if [[ $soc != rk3318 ]]; then
	"$mkimage" -A arm64 -O linux -T script -C none -n "$soc chain" -d "$script" "$out/aml_autoscript"
fi
python3 "$here/verify-bootloader.py" "$soc" "$out" "$build/u-boot" "$build/$binary"
