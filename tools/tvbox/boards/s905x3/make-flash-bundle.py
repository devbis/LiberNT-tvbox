#!/usr/bin/env python3
# PROJECT: LiberNT TV box boot media
# LICENSE: GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE: Turn a dump of the box's own bootloader into the files that install our U-Boot into the eMMC from the
#          boot stick (see FLASHING.md). The Amlogic blobs never leave the owner's machine: they come from the dump.
#
# usage: make-flash-bundle.py --gxlimg PATH --dump boot0.img --uboot u-boot.bin --out DIR
#
# <dump> is the 4 MiB eMMC boot area boot0 with the box's own bootloader (UMS "bt-0" mode or dd). Nothing is written
# to the box by this tool. DIR/boot0/ is step 1 (flash boot0), DIR/boot1/ is step 2 (only after the box has booted from
# the new boot0), DIR/restore/ holds the way back. The eMMC user area is never written: the GPT is there.
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
import zlib

SZ = 4 * 1024 * 1024
ENV_SZ = 0x10000                    # our U-Boot keeps its environment in the last 64 KiB of boot0: never write there
HDR = bytes.fromhex('0100000000200100')     # start of sector 0 of boot0/boot1
CHK = 0x200 + 0x10000               # sector 0 + BL2: must be the same on the box, sector 0 holds the BL2 checksum
IMG = 'x3-boot.img'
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


# U-Boot commands, carried by x3-flash.env. The U-Boot on the box or the stick imports the whole file and then does
# "run flash_run": these definitions replace its built-in ones, which write the bootloader to the USER AREA (over the
# GPT). The x3f_* names differ from the built-in x3_* ones on purpose: should the built-in flash_run ever run with this
# file, it finds no image name and writes nothing.
# Sector 0 of the boot area is only read; the image goes to sector 1.
FLASH_CMDS = '''\
flash_same=setenv flash_eq 0; if mmc read ${flash_cur_addr} 1 0x${x3f_blks}; then crc32 ${flash_cur_addr} 0x${x3f_size} ${flash_cur_crc_addr}; if itest.l *${flash_cur_crc_addr} == 0x${x3f_crcs}; then setenv flash_eq 1; fi; fi
flash_write=setenv flash_res FAIL; for i in 1 2 3; do if test ${flash_res} = FAIL; then if mmc write ${flash_img_addr} 1 0x${x3f_blks}; then run flash_same; if itest ${flash_eq} == 1; then setenv flash_res donE; fi; fi; fi; done
flash_guard=setenv flash_go 1; if itest ${x3f_part} == 2; then setenv flash_go 0; if mmc dev 2 1; then run flash_same; setenv flash_go ${flash_eq}; fi; if mmc dev 2 2; then echo boot0 holds this image: ${flash_go}; else setenv flash_go 0; fi; fi
flash_area=setenv flash_res Err4; if mmc read ${flash_cur_addr} 0 0x${x3f_chk_blks}; then crc32 ${flash_cur_addr} 0x${x3f_chk_size} ${flash_cur_crc_addr}; if itest.l *${flash_cur_crc_addr} == 0x${x3f_chk_crcs}; then run flash_same; if itest ${flash_eq} == 1; then echo Already installed; setenv flash_res donE; else setenv flash_res Err5; run flash_guard; if itest ${flash_go} == 1; then run flash_write; fi; fi; fi; fi
flash_run=x3disp FLSH; x3led on; echo Flashing eMMC boot area ${x3f_part}, 1 is boot0 and 2 is boot1; setenv flash_res Err0; if fatload usb 0 ${flash_img_addr} ${x3f_img}; then setenv flash_res Err1; if itest 0x${filesize} == 0x${x3f_size}; then setenv flash_res Err2; crc32 ${flash_img_addr} 0x${x3f_size} ${flash_crc_addr}; if itest.l *${flash_crc_addr} == 0x${x3f_crcs}; then setenv flash_res Err3; if mmc dev 2 ${x3f_part}; then run flash_area; fi; fi; fi; fi; mmc dev 2 0; echo Flash result: ${flash_res}; x3disp ${flash_res}; if test ${flash_res} = FAIL; then echo Write FAILED, keep the power on; while itest 1 == 1; do sleep 1; done; fi; sleep 5; x3led off
'''


def write_step(d, part, img, chk):
    os.makedirs(d, exist_ok=True)
    open(os.path.join(d, IMG), 'wb').write(img)
    open(os.path.join(d, 'x3-flash.env'), 'w', newline='\n').write(
        'x3f_img=%s\nx3f_part=%d\nx3f_size=%x\nx3f_blks=%x\nx3f_crcs=%s\nx3f_chk_size=%x\nx3f_chk_blks=%x\n'
        'x3f_chk_crcs=%s\n' % (IMG, part, len(img), len(img) // 512, swapped(crc(img)), CHK, CHK // 512,
                               swapped(crc(chk))) + FLASH_CMDS)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--gxlimg', required=True)
    ap.add_argument('--dump', required=True, help="4 MiB dump of the eMMC boot area boot0 (the box's own bootloader)")
    ap.add_argument('--uboot', required=True, help='u-boot.bin built by tools/tvbox/build-uboot.sh s905x3')
    ap.add_argument('--out', required=True)
    a = ap.parse_args()

    dump = open(a.dump, 'rb').read()
    if len(dump) != SZ:
        die('the dump must be exactly 4 MiB (the whole boot0 area), got %d bytes' % len(dump))
    if not dump.startswith(HDR):
        die('sector 0 of the dump is not a boot0/boot1 header: use a dump of boot0, not of the eMMC user area')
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
        img = open(fip, 'rb').read()
        img += bytes(-len(img) % 512)
        if img[:0x10000] != dump[0x200:CHK]:
            die('BL2 of the new image is not the one of the dump: sector 0 of boot0 would not match it')
        if 512 + len(img) > SZ - ENV_SZ:
            die('the image does not fit into the boot area')
        stock = dump[512:SZ - ENV_SZ].rstrip(b'\0')
        stock += bytes(-len(stock) % 512)

        # 3. write the bundle
        out = a.out
        write_step(os.path.join(out, 'boot0'), 1, img, dump[:CHK])
        write_step(os.path.join(out, 'boot1'), 2, img, dump[:CHK])
        # going back must not depend on the order: no "boot0 first" check for the stock image
        write_step(os.path.join(out, 'restore', 'boot0'), 1, stock, dump[:CHK])
        write_step(os.path.join(out, 'restore', 'boot1'), 2, stock, dump[:CHK])
        with open(os.path.join(out, 'restore', 'boot1', 'x3-flash.env'), 'a', newline='\n') as f:
            f.write('flash_guard=setenv flash_go 1\n')
        print('new image: %d bytes, crc32 %s; stock image: %d bytes, crc32 %s' %
              (len(img), crc(img), len(stock), crc(stock)))
        print('Step 1: copy the two files of boot0/ to the stick (FAT partition) and flash.')
        print('Step 2: ONLY after the box has booted from the new boot0, do the same with boot1/.')
        print('To go back, use restore/boot0 (and restore/boot1 if step 2 was done).')
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == '__main__':
    main()
