# Building the Vontar X3 boot image (FIP) with our own U-Boot

This describes how to turn `u-boot.bin` (see `u-boot-patches/` and `tools/tvbox/build-uboot.sh`) into an image the
S905X3 boot ROM can start by itself, instead of chain-loading it from the stock U-Boot with `loady` + `go`.

**Status:** the packaging method is verified (with the stock BL33 it reproduces the stock bootloader byte for byte), and
an image built this way boots the box from the eMMC boot areas.

**Rules for writing to the eMMC** (details in "Writing to the eMMC"):

1. **Never write the bootloader to the user area.** It holds the GPT now; a bootloader image there destroys the
   partition table.
2. **Write a new image to `boot0` only**, and leave `boot1` alone.
3. **Update `boot1` only after the new image has booted from `boot0`.**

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

The bootloader lives in the eMMC boot areas `boot0` and `boot1`: sector 0 is a small header, the image starts at
sector 1. (The stock layout had a third copy at the start of the user area; the GPT is there now.) Take the **stock**
dump of `boot0` from your backup and drop its first sector:

```sh
tail -c +513 boot0.img > bl.bin                # 4 MiB - 512 bytes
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

## Writing to the eMMC

Only `boot0` and `boot1` are ever written, one at a time, `boot0` first. **Never write to the user area**
(`/dev/mmcblkN`, the `bootloader` partition, the `diSC` UMS disk): its first sectors are the GPT.

Before you start:

- keep the stock `boot0.img`, `boot1.img` and `SHA256SUMS` off the box, and also dump the current, working `boot0`;
- have the way back ready: an SD card with a bootable image (FIP from sector 1), or maskrom (above). Do not count on
  `boot1` as an automatic fallback: the ROM moves on only when a copy is invalid at its own level (bad header or BL2).
  A valid BL2 with a broken U-Boot in `boot0` just hangs;
- keep the stock sector 0 of each boot area. It carries the checksum of BL2, so it stays valid only while the image
  uses the stock `bl2.sign`. An image written at sector 0, over the header, does not boot.

### Step 1: boot0 only

Boot the box into Linux, or hold the AV button for 12 s to export `boot0` (`bt-0`) over USB. In Linux on the box
(`N` is the eMMC number; check it with `lsblk`, it differs between kernels):

```sh
IMG=u-boot-fip-maskrom.bin
DEV=/dev/mmcblkNboot0                          # the whole exported disk when using UMS
cmp -n 65536 $IMG blobs/bl2.sign               # must be the stock BL2
echo 0 > /sys/block/mmcblkNboot0/force_ro      # not needed over UMS
dd if=$IMG of=$DEV bs=512 seek=1 conv=notrunc,fsync
echo 1 > /sys/block/mmcblkNboot0/force_ro
echo 3 > /proc/sys/vm/drop_caches
dd if=$DEV bs=512 skip=1 | cmp -n $(stat -c %s $IMG) - $IMG && echo OK
```

`seek=1` keeps sector 0. Write only the image, without padding it to 4 MiB: U-Boot keeps its environment in the last
64 KiB of `boot0`. Go on only if the read-back prints `OK`.

### Step 2: check that boot0 boots

Remove the SD card and the USB stick, switch the power off and on (a warm reset is not enough) and watch the UART:

- the U-Boot banner must show the **build date of the new image**. An old date means that the ROM rejected `boot0` and
  started the old copy from `boot1`: the test has failed even though the box works;
- the systems you use must start (Android by default).

If it fails, do not touch `boot1`. Start the box from the SD card or maskrom and write the saved `boot0` back.

### Step 3: boot1

Only after step 2 has passed, repeat the commands of step 1 with `mmcblkNboot1` (AV button: 18 s, `bt-1`) and the same
image, read it back, and power-cycle once more.
