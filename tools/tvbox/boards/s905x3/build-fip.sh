#!/bin/sh
# Build a bootable Amlogic FIP image (BL2 + DDR fw + BL30 + BL31 + our U-Boot as BL33) for the Vontar X3.
# usage: build-fip.sh <gxlimg> <vendor-blobs-dir> <u-boot.bin> <out.bin>
# <vendor-blobs-dir> holds the blobs unpacked from the stock bootloader with `gxlimg -t fip -e` (never committed):
#   bl2.sign bl30.enc bl31.enc ddr4_1d.fw ddr4_2d.fw ddr3_1d.fw piei.fw lpddr4_1d.fw lpddr4_2d.fw diag_lpddr4.fw aml_ddr.fw lpddr3_1d.fw
# The result starts with bl2.sign (64 KiB) and is what pyamlboot's boot-g12.py loads over USB (maskrom).
#
# With the stock BL33 in place of ours this reproduces the stock bootloader byte for byte (checked). Two tricks make that so:
#  - gxlimg packs BL3x tightly only when the file starts with its own signature headers, which it then skips (0x490 for
#    a @KEY block, +0x290 more for BL30), so the stock blobs get a dummy '@KEY' prefix of that size;
#  - gxlimg writes a TOC entry for the empty BL32, the stock image has an all-zero slot there: zero it and redo the TOC hash.
set -e
G=$1 X=$2 UB=$3 OUT=$4
T=$(mktemp -d)
python3 - "$X" "$T" <<'PY'
import sys
x, t = sys.argv[1:3]
for name, pad in (('bl30.enc', 0x720), ('bl31.enc', 0x490)):
    open('%s/%s' % (t, name), 'wb').write(b'@KEY' + bytes(pad - 4) + open('%s/%s' % (x, name), 'rb').read())
PY
"$G" -t bl3x -z lz4 -s "$UB" "$T/bl33.enc"
"$G" -t fip --bl2 "$X/bl2.sign" \
  --ddrfw "$X/ddr4_1d.fw" --ddrfw "$X/ddr4_2d.fw" --ddrfw "$X/ddr3_1d.fw" --ddrfw "$X/piei.fw" \
  --ddrfw "$X/lpddr4_1d.fw" --ddrfw "$X/lpddr4_2d.fw" --ddrfw "$X/diag_lpddr4.fw" --ddrfw "$X/aml_ddr.fw" \
  --ddrfw "$X/lpddr3_1d.fw" --bl30 "$T/bl30.enc" --bl31 "$T/bl31.enc" --bl33 "$T/bl33.enc" --rev v3 "$OUT"
python3 - "$OUT" <<'PY'
import hashlib, sys
d = bytearray(open(sys.argv[1], 'rb').read())
d[0x10110:0x10130] = bytes(0x20)
d[0x13fe0:0x14000] = hashlib.sha256(bytes(d[0x10010:0x13fe0])).digest()
open(sys.argv[1], 'wb').write(d)
PY
rm -rf "$T"
