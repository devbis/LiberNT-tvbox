#!/bin/sh
# Keep the original H96 build paths for local callers of the CI packer.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
MKIMAGE=${MKIMAGE:-"$root/build/tools/mkimage"} \
	exec "$root/tools/tvbox/boards/rk3318/build-chain-image.sh" \
	"${1:-$root/build/u-boot-dtb.bin}" \
	"${2:-$root/LiberNT-H96-Max-V11-U-Boot-Chain.uImage}"
