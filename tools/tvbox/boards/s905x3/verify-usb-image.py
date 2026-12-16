#!/usr/bin/env python3
# PROJECT: LiberNT TV box boot media
# LICENSE: GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE: Verify the Vontar X3 MBR, USB and RAM FAT contents and BCD system device.
import struct
import subprocess
import sys
from pathlib import Path


def require(condition, message):
    if not condition:
        raise SystemExit(message)


def extract(volume, name, expected):
    target = work / Path(name).name
    if target == expected:
        target = work / ("read-" + target.name)
    subprocess.run([system / "tools/fatten", volume, "-extract", name, target], check=True)
    require(target.stat().st_size and target.read_bytes() == expected.read_bytes(), f"Invalid {name}")
    return target


work, system, bootloader = map(Path, sys.argv[1:])
ntfs = system / "system.ntfs"
fat = work / "disk.fat"
with (work / "disk.img").open("rb") as disk:
    mbr = disk.read(512)
    signature, = struct.unpack_from("<I", mbr, 440)
    require(signature and mbr[510:] == b"\x55\xaa" and not any(mbr[478:510]), "Invalid MBR")
    for index, expected in enumerate([(128, 12, 2048, 131072), (0, 7, 163840, ntfs.stat().st_size // 512)]):
        entry = struct.unpack_from("<B3xB3xII", mbr, 446 + index * 16)
        require(entry == expected, f"Unexpected MBR partition {index + 1}")
    start = entry[2]
    disk.seek(2048 * 512)
    data = disk.read(131072 * 512)
    require(data[82:90] == b"FAT32   ", "Expected FAT32 boot volume")
    fat.write_bytes(data)
    disk.seek(start * 512)
    bpb = disk.read(512)
    require(ntfs.stat().st_size % 512 == 0 and bpb[3:11] == b"NTFS    "
            and struct.unpack_from("<I", bpb, 28)[0] == start, "Invalid NTFS volume or offset")
    disk.seek(start * 512)
    with ntfs.open("rb") as source:
        for chunk in iter(lambda: source.read(4194304), b""):
            require(disk.read(len(chunk)) == chunk, "NTFS payload differs")

for name in ("aml_autoscript", "u-boot.bin"):
    extract(fat, name, bootloader / name)
esp = extract(fat, "esp.img", work / "esp.img")
require(esp.stat().st_size == 16 * 1024 * 1024, "Unexpected RAM ESP size")
dtb = "meson-sm1-hk1box-vontar-x3.dtb"
extract(esp, "dtb/amlogic/" + dtb, bootloader / dtb)
for name in ("EFI/BOOT/bootaa64.efi", "EFI/LiberNT/Boot/bootmgfw.efi"):
    extract(esp, name, system / name)
bcd = extract(esp, "EFI/LiberNT/Boot/BCD", work / "BCD").read_bytes()
device = bytes(16) + struct.pack("<IIIIQ12xII28x", 6, 0, 0x48, 0, start * 512, 1, signature)
require(bcd.startswith(b"regf") and device in bcd, "BCD is missing the MBR system device")
print("Verified USB MBR, FAT32, RAM ESP, BCD and NTFS payload")
