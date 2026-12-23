# Installing the LiberNT U-Boot into the Vontar X3 eMMC

**Read this first.** This replaces the box's own bootloader in the eMMC boot areas `boot0` and `boot1`. If the new
bootloader does not start, the box shows nothing and needs a recovery (an SD card with a bootable image, or maskrom).
The install is **optional**: the box works fine with the USB stick and the stock bootloader (the stick chain-loads our
U-Boot). Do it only if you want the box to boot Android by default and LiberNT from the stick by the AV button without
the stock bootloader in between.

**The rules:**

1. **The eMMC user area is never written.** The GPT is there; a bootloader image written to it destroys the partition
   table.
2. **Flash `boot0` first, and only `boot0`.**
3. **Flash `boot1` only after the box has booted from the new `boot0`.**

**Do not use bundles made by older versions of `make-flash-bundle.py`** (they contain `x3-bootloader.img` or
`x3-stock.img`): they write to the user area. The old `restore` bundle does it without any check. Delete them, also
from the stick.

Status: the stick procedure below has not been run on a box yet.

## What you need

- the LiberNT boot stick for the Vontar X3 (USB image) and the box;
- a PC with Python 3 and `gxlimg` (https://github.com/repk/gxlimg, built from commit `6d346b4` or later; a Linux build for
  the release page is planned);
- the `u-boot.bin` from the same release as the stick (`bootloader-s905x3` artifact);
- a USB A-A cable, for the backup;
- the way back: an SD card with a bootable image (FIP from sector 1), or the cable and maskrom;
- the UART, to check in step 4 which copy of the bootloader has started.

## 1. Back up (mandatory)

Start the box from the stick and keep the AV button held for 12 s: the display shows `bt-0` and `boot0` appears on the PC as a 4 MiB USB disk
(connect the box's USB port to the PC with an A-A cable; one mode per boot, power-cycle to leave). For `boot1` hold it
for 18 s (`bt-1`). Check that the disk is 4 MiB: a disk of many gigabytes is the user area (`diSC`), released too early.

```sh
dd if=/dev/sdX of=boot0.img bs=512 count=8192
dd if=/dev/sdX of=boot1.img bs=512 count=8192           # after the power cycle, in the bt-1 mode
```

Only read from these disks. Store the files on **two** different media.

## 2. Build the install files on the PC

```sh
python3 make-flash-bundle.py --gxlimg ./gxlimg --dump boot0.img --uboot u-boot.bin --out bundle
```

The tool checks that the dump is a `boot0` area of a Vontar-X3-type box (a dump of the user area is refused), unpacks
*your* bootloader blobs from it, and builds a new image that has our U-Boot in place of the old one. It writes:

| directory | purpose |
|---|---|
| `bundle/boot0/` | step 3: installs the new image into `boot0` |
| `bundle/boot1/` | step 5: installs the same image into `boot1` |
| `bundle/restore/boot0/`, `bundle/restore/boot1/` | the way back: the bootloader from your dump |

Each directory holds `x3-boot.img` (the image) and `x3-flash.env` (its checksums and the U-Boot commands that write it).
These commands replace the ones built into U-Boot, which write to the user area, so always copy both files together.
Use one and the same bundle for steps 3 and 5: every run of the tool gives an image with a different checksum, and step 5
refuses an image that is not the one in `boot0`.
The Amlogic blobs come from your dump and are never published by this project.

## 3. Flash boot0 from the stick

Copy both files from `bundle/boot0/` to the root of the stick's FAT partition (`X3BOOT`). Start the box from the stick as
usual (button held at power-on, or `reboot update` in Android). Before LiberNT boots, the box:

1. reads the image, checks its size and checksum;
2. reads sector 0 and BL2 of `boot0` and compares them with your dump: **if they differ, nothing is written**;
3. writes the image from sector 1, reads it back and compares; tries up to three times.

Sector 0 (the header with the BL2 checksum) and the end of `boot0` (the U-Boot environment) are not written.

| display | meaning |
|---|---|
| `FLSH` | working |
| `donE` | installed and verified, or already installed |
| `Err0` | image file missing |
| `Err1` | wrong image size |
| `Err2` | the image on the stick is damaged |
| `Err3` | no eMMC, or the boot area cannot be selected |
| `Err4` | sector 0 or BL2 differs from your dump, or cannot be read |
| `Err5` | `boot1` only: `boot0` does not hold this image, do step 3 first |
| `FAIL` | the readback did not match three times: **do not power off**, see "Going back" |

With any `Err` code nothing has been written.

## 4. Check that the box boots from boot0

Delete `x3-flash.env` from the stick, remove the stick and the SD card, switch the power off and on, and watch the UART:

- the U-Boot banner must show the **build date of the new `u-boot.bin`**. An old date means that `boot0` was rejected and
  the old copy in `boot1` has started: the check has failed even though the box works;
- Android must start without the button.

If the check fails, **do not flash `boot1`**; go back instead.

## 5. Flash boot1

Only after step 4 has passed: copy both files from `bundle/boot1/` to the stick and flash as in step 3. The box refuses
(`Err5`) while `boot0` does not hold the same image, but it cannot know whether that image has booted: that is what
step 4 is for. Then delete `x3-flash.env` from the stick and power-cycle once more.

## Going back

Put both files from `bundle/restore/boot0/` on the stick and start from it as in step 3. If you have done step 5, repeat
with `bundle/restore/boot1/`. This writes the bootloader from your dump and verifies it.

`boot1` is not an automatic fallback: the boot ROM uses it only when `boot0` has a bad header or BL2. With a broken
U-Boot in `boot0` the box does not start at all. Then:

- start it from an SD card with a bootable image (FIP from sector 1) and write `boot0` back from there, as described in
  FIP.md; or
- use maskrom: make the eMMC unreadable at power-on (test points), connect the A-A cable to the PC (the box shows up as
  `1b8e:c003`) and load an image into RAM with `boot-g12.py` from pyamlboot (see FIP.md). This has not been tried yet.

Never write a recovery image to the user area either.
