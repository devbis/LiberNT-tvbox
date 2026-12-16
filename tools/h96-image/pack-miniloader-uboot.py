# PROJECT: LiberNT TV box boot media
# LICENSE: GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE: Wrap U-Boot for the Rockchip miniloader.
# COPYRIGHT: Copyright 2026 LiberNT contributors
import hashlib
import struct
import sys
from pathlib import Path

uboot_bin_path, package_path = sys.argv[1:]
partition_size = 4 * 1024 * 1024
loader_header_size = 2048
uboot_slot_size = 1024 * 1024
uboot_slot_count = 4
uboot_load_address = 0x00800000

uboot_bin = Path(uboot_bin_path).read_bytes()
if not 0 < len(uboot_bin) <= uboot_slot_size - loader_header_size:
    raise SystemExit(f"Invalid U-Boot size for a Rockchip loader slot: {len(uboot_bin)} bytes")

payload_size = (len(uboot_bin) + 3) & ~3
payload = uboot_bin + bytes(payload_size - len(uboot_bin))

crc_table = []
for value in range(256):
    crc = value << 24
    for _ in range(8):
        crc = ((crc << 1) ^ 0x04C11DB7) & 0xFFFFFFFF if crc & 0x80000000 else (crc << 1) & 0xFFFFFFFF
    crc_table.append(crc)

crc = 0
for value in payload:
    crc = ((crc << 8) ^ crc_table[((crc >> 24) ^ value) & 0xFF]) & 0xFFFFFFFF

hash_len = 32
loader_hash = hashlib.sha256(
    payload + struct.pack("<III", uboot_load_address, payload_size, hash_len)
).digest()
js_hash = 0x47C6A7E6
for value in payload:
    js_hash = (js_hash ^ ((js_hash << 5) + value + (js_hash >> 2))) & 0xFFFFFFFF

header = bytearray(loader_header_size)
struct.pack_into(
    "<8s6I32sI",
    header,
    0,
    b"LOADER  ",
    0,
    0,
    uboot_load_address,
    payload_size,
    crc,
    hash_len,
    loader_hash,
    js_hash,
)
slot = bytes(header) + payload
slot += bytes(uboot_slot_size - len(slot))
uboot = slot * uboot_slot_count
if len(uboot) != partition_size:
    raise SystemExit(f"Rockchip U-Boot package must be 4 MiB, got {len(uboot)} bytes")

Path(package_path).write_bytes(uboot)
