#!/usr/bin/env python3
# PROJECT: LiberNT TV box boot media
# LICENSE: GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE: Turn a dump of the box's own bootloader into the files that install our U-Boot into the eMMC from the
#          boot stick (see FLASHING.md). The Amlogic blobs never leave the owner's machine: they come from the dump.
#
# usage: make-flash-bundle.py --gxlimg PATH --dump bootloader.img --uboot u-boot.bin --out DIR
#
# <dump> is the first 4 MiB of the eMMC user area, read from the box (UMS "diSC" mode or dd). Nothing is written to
# the box by this tool. The files for the stick are written to DIR; DIR/restore/ holds the way back.
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
import zlib

SZ = 4 * 1024 * 1024
FW = ['ddr4_1d.fw', 'ddr4_2d.fw', 'ddr3_1d.fw', 'piei.fw', 'lpddr4_1d.fw', 'lpddr4_2d.fw', 'diag_lpddr4.fw',
      'aml_ddr.fw', 'lpddr3_1d.fw']
BLOBS = ['bl2.sign', 'bl30.enc', 'bl31.enc'] + FW


def crc(data):
    return '%08x' % (zlib.crc32(data) & 0xffffffff)


def swapped(c):
    # U-Boot's crc32 command stores the result big endian; the script reads it back as a little endian word
    return '%08x' % int.from_bytes(bytes.fromhex(c), 'little')


def die(msg):
    print('error: ' + msg, file=sys.stderr)
    sys.exit(1)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--gxlimg', required=True)
    ap.add_argument('--dump', required=True, help="4 MiB dump of the eMMC user-area start (the box's own bootloader)")
    ap.add_argument('--uboot', required=True, help='u-boot.bin built by tools/tvbox/build-uboot.sh s905x3')
    ap.add_argument('--out', required=True)
    a = ap.parse_args()

    dump = open(a.dump, 'rb').read()
    if len(dump) != SZ:
        die('the dump must be exactly 4 MiB (the first 8192 sectors of the eMMC), got %d bytes' % len(dump))
    if any(dump[:512]):
        die('sector 0 of the dump is not zero: this looks like a boot0/boot1 dump, not the user-area bootloader')
    uboot = open(a.uboot, 'rb').read()
    if len(uboot) < 0x10000 or len(uboot) > 0x300000:
        die('u-boot.bin has an implausible size')

    here = os.path.dirname(os.path.abspath(__file__))
    work = tempfile.mkdtemp(prefix='x3bundle-')
    try:
        # 1. unpack the owner's blobs
        bl = os.path.join(work, 'bl.bin')
        open(bl, 'wb').write(dump[512:])
        blobs = os.path.join(work, 'blobs')
        os.mkdir(blobs)
        r = subprocess.run([a.gxlimg, '-t', 'fip', '-e', bl, blobs], capture_output=True, text=True)
        missing = [b for b in BLOBS if not os.path.isfile(os.path.join(blobs, b)) or
                   os.path.getsize(os.path.join(blobs, b)) == 0]
        if r.returncode != 0 or missing:
            die('this is not a bootloader dump of the supported kind (gxlimg could not unpack it%s)' %
                (', missing: ' + ' '.join(missing) if missing else ''))
        if os.path.getsize(os.path.join(blobs, 'bl2.sign')) != 0x10000:
            die('unexpected BL2 size, refusing')

        # 2. build the FIP with our U-Boot as BL33
        fip = os.path.join(work, 'fip.bin')
        r = subprocess.run(['sh', os.path.join(here, 'build-fip.sh'), a.gxlimg, blobs, a.uboot, fip],
                           capture_output=True, text=True)
        if r.returncode != 0:
            die('build-fip.sh failed:\n' + r.stdout + r.stderr)
        img = bytes(512) + open(fip, 'rb').read()
        if len(img) > SZ:
            die('the image does not fit into 4 MiB')
        img += bytes(SZ - len(img))

        # 3. write the bundle
        out = a.out
        os.makedirs(os.path.join(out, 'restore'), exist_ok=True)
        old, new = crc(dump), crc(img)
        open(os.path.join(out, 'x3-bootloader.img'), 'wb').write(img)
        open(os.path.join(out, 'x3-flash.env'), 'w').write(
            'x3_img=x3-bootloader.img\nx3_img_crc=%s\nx3_img_crcs=%s\nx3_old_crc=%s\nx3_old_crcs=%s\n' %
            (new, swapped(new), old, swapped(old)))
        shutil.copyfile(a.dump, os.path.join(out, 'restore', 'x3-stock.img'))
        open(os.path.join(out, 'restore', 'x3-flash.env'), 'w').write(
            'x3_img=x3-stock.img\nx3_img_crc=%s\nx3_img_crcs=%s\nx3_old_crc=any\nx3_old_crcs=0\n' %
            (old, swapped(old)))
        print('dump crc32 %s -> new image crc32 %s' % (old, new))
        print('Copy x3-bootloader.img and x3-flash.env to the stick (FAT partition). To go back, copy restore/* instead.')
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == '__main__':
    main()
