# PROJECT: LiberNT TV box boot media
# LICENSE: GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE: Verify the assembled RK3318 disk against its input artifacts.
# COPYRIGHT: Copyright 2026 LiberNT contributors
import struct
import subprocess
import sys
import uuid
import zlib
from pathlib import Path

NAMESPACE = uuid.UUID("354fa6e5-5e45-49af-91bf-1fd2754e470a")
DISK = uuid.uuid5(NAMESPACE, "LiberNT standard disk")
SYSTEM = uuid.uuid5(NAMESPACE, "LiberNT standard system partition")
BASIC = uuid.UUID("ebd0a0a2-b9e5-4433-87c0-68b6b72699c7")
ESP = uuid.UUID("c12a7328-f81f-11d2-ba4b-00a0c93ec93b")
SECTOR = 512


def require(condition, message):
    if not condition:
        raise SystemExit(message)


def read_at(stream, lba, size):
    stream.seek(lba * SECTOR)
    return stream.read(size)


def gpt_entries(image, lba, other, table_lba, last):
    header = read_at(image, lba, 92)
    require(header[:8] == b"EFI PART", f"Missing GPT at LBA {lba}")
    require(struct.unpack_from("<IIII", header, 8)[:2] == (0x10000, 92), "Invalid GPT version or size")
    crc = struct.unpack_from("<I", header, 16)[0]
    require(crc == zlib.crc32(header[:16] + bytes(4) + header[20:]), "Invalid GPT header CRC")
    require(struct.unpack_from("<QQQQ", header, 24) == (lba, other, 34, last - 33),
            "Invalid GPT header LBAs")
    require(header[56:72] == DISK.bytes_le, "Unexpected GPT disk ID")
    table, count, size, crc = struct.unpack_from("<QIII", header, 72)
    require((table, count, size) == (table_lba, 128, 128), "Unexpected GPT table layout")
    entries = read_at(image, table, count * size)
    require(crc == zlib.crc32(entries), "Invalid GPT partition table CRC")
    return entries


def layout_id(index, start, count, kind, name):
    seed = struct.pack("<IIII", index, start, count, kind)
    value = 0x4C624E54 ^ index
    guid = bytearray()
    for _ in range(4):
        value = zlib.crc32(name.encode(), zlib.crc32(seed, value))
        guid.extend(struct.pack("<I", value))
    guid[7] = (guid[7] & 15) | 0x40
    guid[8] = (guid[8] & 63) | 0x80
    return uuid.UUID(bytes_le=bytes(guid))


def check_partition(image, path, lba):
    image.seek(lba * SECTOR)
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(4 * 1024 * 1024), b""):
            require(image.read(len(chunk)) == chunk, f"Disk payload differs from {path.name}")


if sys.argv[1:] == ["--ids"]:
    print(DISK, SYSTEM)
    sys.exit()

work, system, blobs, extlinux, chain = map(Path, sys.argv[1:])
ntfs = system / "system.ntfs"
size = ntfs.stat().st_size
require(size > 0 and size % SECTOR == 0, "Invalid system NTFS size")
with ntfs.open("rb") as source:
    bpb = source.read(SECTOR)
require(bpb[3:11] == b"NTFS    " and struct.unpack_from("<I", bpb, 28)[0] == 163840,
        "Expected an NTFS volume formatted for an 80 MiB start")

disk = work / "disk.img"
last = disk.stat().st_size // SECTOR - 1
with disk.open("rb") as image:
    entries = gpt_entries(image, 1, last, 2, last)
    require(entries == gpt_entries(image, last, 1, last - 32, last), "Backup GPT differs")
    expected = [
        ("uboot", 16384, 8192, 0x0C, BASIC),
        ("trust", 24576, 8192, 0x07, BASIC),
        ("boot", 32768, 131072, 0xEF, ESP),
        ("LiberNT", 163840, size // SECTOR, 0x07, BASIC),
    ]
    for index, (name, start, count, kind, type_id) in enumerate(expected, 1):
        entry = entries[(index - 1) * 128:index * 128]
        unique_id = SYSTEM if name == "LiberNT" else layout_id(index, start, count, kind, name)
        require(entry[:32] == type_id.bytes_le + unique_id.bytes_le
                and struct.unpack_from("<QQQ", entry, 32) == (start, start + count - 1, 0)
                and entry[56:128].decode("utf-16le").rstrip("\0") == name,
                f"Unexpected GPT entry for {name}")
    require(not any(entries[4 * 128:]), "Unexpected extra GPT partitions")

    idb = blobs / "idbloader.bin"
    trust = blobs / "trustos.img"
    require(idb.stat().st_size == 120 * 1024 and idb.read_bytes()[:4] == bytes.fromhex("3b8cdcfc"),
            "Invalid RK3318 IDB loader")
    require(trust.stat().st_size == 4 * 1024 * 1024 and trust.read_bytes()[:4] == b"BL3X",
            "Invalid RK3318 trust image")
    for path, lba in ((idb, 64), (work / "uboot.img", 16384), (trust, 24576), (ntfs, 163840)):
        check_partition(image, path, lba)
    disk_fat = work / "disk.fat"
    disk_fat.write_bytes(read_at(image, 32768, 131072 * SECTOR))

expected_files = {
    "efi/boot/bootaa64.efi": system / "EFI/BOOT/bootaa64.efi",
    "efi/libernt/boot/bootmgfw.efi": system / "EFI/LiberNT/Boot/bootmgfw.efi",
    "efi/libernt/boot/bcd": work / "BCD",
    "extlinux/extlinux.conf": extlinux,
    "dtb/rockchip/rk3318-box.dtb": blobs / "rk3318-box.dtb",
    chain.name.lower(): chain,
}
extracted = work / "fat-file"
bcd = None
for name, path in expected_files.items():
    subprocess.run([system / "rk3318/fatten", disk_fat, "-extract", name, extracted], check=True)
    data = extracted.read_bytes()
    require(data == path.read_bytes(), f"FAT file differs: {name}")
    if name == "efi/libernt/boot/bcd":
        bcd = data
device = (bytes(16) + struct.pack("<IIII", 6, 0, 0x48, 0)
          + SYSTEM.bytes_le + bytes(8) + DISK.bytes_le + bytes(16))
require(bcd and bcd.startswith(b"regf") and device in bcd, "BCD is missing the GPT system device")
print("Verified primary and backup GPT, FAT files, BCD device IDs and NTFS bytes")
