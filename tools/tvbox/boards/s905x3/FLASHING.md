# Installing the LiberNT U-Boot into the Vontar X3 eMMC

**Read this first.** This replaces the box's own bootloader in the first 4 MiB of the eMMC. If the new bootloader does
not start, the box shows nothing and only a hardware recovery (maskrom: the test points on the board, a USB A-A
cable and a PC) brings it back. The install is **optional**: the box works fine with the USB stick and the stock
bootloader (the stick chain-loads our U-Boot). Do it only if you want the box to boot Android by default and
LiberNT from the stick by the AV button without the stock bootloader in between.

Status: verified on one box only. The recovery through maskrom has not been tried yet.

## What you need

- the LiberNT boot stick for the Vontar X3 (USB image) and the box;
- a PC with Python 3 and `gxlimg` (https://github.com/repk/gxlimg, built from commit `6d346b4` or later; a Linux build for
  the release page is planned);
- the `u-boot.bin` from the same release as the stick (`bootloader-s905x3` artifact);
- a USB A-A cable and the UART are **not** needed for the normal path, but keep the cable: it is the way back.

## 1. Back up (mandatory)

Boot the box from the stick with the button held longer than 6 seconds: the display shows `diSC` and the eMMC appears
on the PC as a USB disk (connect the box's USB port to the PC with an A-A cable; one mode per boot, power-cycle to
leave). On the PC copy and keep, for example with `dd`:

```sh
dd if=/dev/sdX of=bootloader.img bs=512 count=8192      # the first 4 MiB of the eMMC = the bootloader dump
dd if=/dev/sdX of=eMMC-first-80M.img bs=1M count=80     # optional: everything before the first partition
```

For the boot0 and boot1 areas hold the button 12 s (`bt-0`) or 18 s (`bt-1`) and copy the 4 MiB disk that appears.
Store the files on **two** different media. Nothing in this procedure touches boot0/boot1, but you want them.

## 2. Build the install files on the PC

```sh
python3 make-flash-bundle.py --gxlimg ./gxlimg --dump bootloader.img --uboot u-boot.bin --out bundle
```

The tool checks that the dump is a Vontar-X3-type Amlogic bootloader, unpacks *your* bootloader blobs from it, and
builds a new 4 MiB image that has our U-Boot in place of the old one. It writes:

| file | purpose |
|---|---|
| `bundle/x3-bootloader.img` | the new first 4 MiB of the eMMC |
| `bundle/x3-flash.env` | the checksums of the image and of the dump it was built from |
| `bundle/restore/x3-stock.img` + `restore/x3-flash.env` | the way back: your own dump |

The Amlogic blobs come from your dump and are never published by this project.

## 3. Flash from the stick

Copy `x3-bootloader.img` and `x3-flash.env` to the root of the stick's FAT partition (`X3BOOT`). Start the box from
the stick as usual (button held at power-on, or `reboot update` in Android). Before LiberNT boots, the box:

1. reads the image, checks its size and checksum;
2. reads the current first 4 MiB of the eMMC and compares them with the dump the image was built from: **if it is
   not the same, nothing is written**;
3. writes, reads back and compares; retries up to three times; shows `donE` when the readback matches.

Display codes: `FLSH` working; `donE` installed and verified (or already installed); `Err0` image file missing;
`Err1` image is not 4 MiB; `Err2` image on the stick is damaged; `Err3` no eMMC; `Err4` the eMMC does not hold the dump
the image was built from (not flashed); `FAIL` the readback did not match three times: **do not power off**, see below.
Remove `x3-flash.env` from the stick afterwards (flashing again is harmless: it recognises the installed image).

Power-cycle the box without the button: Android starts from our U-Boot.

## Going back

Put the files from `bundle/restore/` (`x3-stock.img` and `x3-flash.env`) on the stick instead, and start from the stick
as in step 3. This writes your original dump back, whatever the eMMC holds now, and verifies it.

If the box does not start at all (no display, no UART output): maskrom. Short the eMMC test points while powering on,
connect the A-A cable to the PC (the box shows up as `1b8e:c003`), load a bootloader image into RAM with
`boot-g12.py` from pyamlboot (a stock `bl2 + FIP` built from your dump, see FIP.md), and from the stock U-Boot that
comes up write your `bootloader.img` back. This path is described in FIP.md; it is not yet tested on real hardware.
