# Building the Vontar X3 boot image (FIP) with our own U-Boot

This describes how to turn `u-boot.bin` (see `u-boot-patches/` and `tools/tvbox/build-uboot.sh`) into an image the
S905X3 boot ROM can start by itself, instead of chain-loading it from the stock U-Boot with `loady` + `go`.

**Status:** the packaging method is verified (with the stock BL33 it reproduces the stock bootloader byte for byte).
The result has **not been started on the box yet**; nothing here writes to the eMMC. Do not flash the eMMC until the
image has been started over USB (maskrom, below) and a way back has been tried.

## No keys involved

The stock chain on this box is integrity-checked with SHA-256 only. Every block header (`@AML`) carries the SHA-256
of its payload and of the header itself; there is no RSA signature and no AES key in the images we dumped, and
`gxlimg -s` only produces those hash headers. So nothing secret is needed to build or boot the image, and no key
material is (or must be) kept in this repository. If the SoC had secure boot enabled in its efuses this would not
hold; the stock boot log (`POC:F`, plain `@AML` blocks) does not suggest that.

What you do need are the **stock binary blobs**, taken from your own backup of the box. They are Amlogic's, are not
committed here, and are never to be: BL2, the DDR firmwares, BL30 and BL31.

## Inputs

| Input | Where it comes from |
|---|---|
| `gxlimg` | https://github.com/repk/gxlimg, built from commit `6d346b4` ("g12a: add BL33 LZ4 compression") or later. On macOS it needs shims for `endian.h` and a few Linux headers. |
| Stock blobs | unpacked from the stock bootloader, see below |
| `u-boot.bin` | `tools/tvbox/build-uboot.sh` output (linked for 0x01000000) |
| `python3`, OpenSSL (for gxlimg) | build host |

### Unpacking the stock blobs

The eMMC holds three copies of the bootloader: the first 4 MiB of the user area (`bootloader` partition), `boot0` and
`boot1`. The `bootloader` dump is `512 zero bytes + the image`; sector 0 of `boot0`/`boot1` is a small header. Take
the dump of the user-area partition and drop its first sector:

```sh
tail -c +513 bootloader.img > bl.bin           # 4 MiB - 512 bytes
mkdir blobs && gxlimg -t fip -e bl.bin blobs   # writes bl2.sign bl30.enc bl31.enc ddr*.fw piei.fw aml_ddr.fw ... bl33.enc
```

The build only uses `bl2.sign`, `bl30.enc`, `bl31.enc` and the nine firmware files; the stock `bl33.enc` is the old
U-Boot and is what we replace. (`*.dat` are extractor by-products and are not used.)

## Building

```sh
tools/tvbox/boards/s905x3/build-fip.sh /path/to/gxlimg blobs u-boot.bin u-boot-fip-maskrom.bin
```

The output starts with `bl2.sign` (64 KiB) followed by the FIP (TOC at 0x10000), which is the layout the USB boot
tool expects. What the script does, and why:

1. **BL33.** `gxlimg -t bl3x -z lz4 -s u-boot.bin`: LZ4C-compress, then add the `@AML` block with the payload hash
   (the stock BL33 is LZ4C as well; its header is 16 zero bytes + a 0x290 byte `@AML` block + the payload).
2. **Dummy prefixes on BL30 and BL31.** `gxlimg -t fip` (v3) packs BL3x images tightly only when the input starts with
   gxlimg's own signature headers, which it then skips (0x490 bytes for an `@KEY` block, plus 0x290 more for BL30).
   Otherwise it rounds each image up to 16 KiB. The comment in `fip.c` says the rounding breaks the ROM's payload
   hash check on G12A, and the stock image is tight. The stock blobs have no such header, so the script prepends a
   zero-filled `@KEY` block of exactly that size (0x720 for BL30, 0x490 for BL31) and lets gxlimg skip it again.
3. **FIP.** `gxlimg -t fip --rev v3` with the DDR firmwares in the stock order:
   `ddr4_1d ddr4_2d ddr3_1d piei lpddr4_1d lpddr4_2d diag_lpddr4 aml_ddr lpddr3_1d` (the order is the one of the stock image; keep it).
4. **Empty BL32 slot.** gxlimg writes a TOC entry (with a UUID) for the empty BL32; the stock image has an all-zero
   slot (0x10110..0x1012f). The script zeroes it and recomputes the TOC hash, SHA-256 of 0x10010..0x13fe0, stored at
   0x13fe0.

### Self-check

Run the script with the **stock** BL33 instead of ours to prove the method: take the stock BL33 payload as input
(feed `bl33.enc` with a 0x490-byte `@KEY` dummy prefix in place of the gxlimg step) and compare with `bl.bin`:

```sh
cmp out.bin bl.bin -n $(stat -f %z out.bin)    # identical, the rest of bl.bin is zero padding
```

This was done for the current script; BL2, the DDR firmwares, BL30, BL31 and every TOC byte match the stock image.
Re-do it whenever the script or gxlimg changes.

## Starting it without touching the eMMC (maskrom)

The ROM boot order is eMMC, SD, USB. To get the USB mode the eMMC must be made unreadable at power-up (the box
has test points for this), then the ROM enumerates as `1b8e:c003`. On the host (Linux, USB A-A cable to the box's USB
port, `libusb` present):

```sh
pip install pyamlboot            # or unpack the pyusb + pyamlboot wheels and set PYTHONPATH
python3 boot-g12.py u-boot-fip-maskrom.bin
```

`boot-g12.py` loads the first 64 KiB (BL2) to SRAM, runs it, then serves the rest (the FIP) on BL2's request.
Watch the UART (115200 8N1, `ttyS0` pins): BL2 banner, `BL31`, then our U-Boot (`x3 #` / autoboot). Nothing is written
anywhere, a power cycle returns to the eMMC.

## Writing to the eMMC (not done yet)

Only after the image has booted from maskrom, UMS writes were tested on a harmless partition, and the way back
(maskrom + the dumped stock `bootloader.img`/`boot0`/`boot1`) was tried:

- all **three** copies have to be written (user-area `bootloader`, `boot0`, `boot1`): the ROM reads the user-area copy
  first and falls back to boot0, then boot1 only when a copy is invalid at the ROM level (bad BL2/FIP header); a valid
  BL2 with a bad BL33 does not fall back;
- the user-area copy is `512 zero bytes + image`; `boot0`/`boot1` keep their stock sector 0 header;
- the box can export boot0/boot1 itself (hold the AV button 12 s for boot0, 18 s for boot1, see the U-Boot env);
- keep `bootloader.img`, `boot0.img`, `boot1.img` and `SHA256SUMS` from the original dump off the box.
