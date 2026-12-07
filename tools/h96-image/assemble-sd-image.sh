#!/usr/bin/env bash
set -euo pipefail

# Assemble the bootable SD image for the H96 Max V11: the LiberNT disk image plus the
# RK3318 miniloader (LBA 64), U-Boot (LBA 16384) and trust (LBA 24576).

here=$(cd -- "$(dirname -- "$0")" && pwd)

# Usage: assemble-sd-image.sh <LiberNT.img> <u-boot-dtb.bin> <output.img>
if (($# != 3)); then
	echo "Usage: $0 LiberNT.img u-boot-dtb.bin output.img" >&2
	exit 2
fi
source_img=$1
uboot_binary=$2
output_img=$3
idb_source="$here/blobs/idbloader.bin"
trust_package="$here/blobs/trustos.img"

for input in "$source_img" "$idb_source" "$trust_package" "$uboot_binary"; do
	if [[ ! -f "$input" ]]; then
		echo "Required input not found: $input" >&2
		exit 1
	fi
done

mkdir -p "$(dirname -- "$output_img")"
tmp_img=$(mktemp "${output_img}.tmp.XXXXXX")
cleanup() {
	rm -f "$tmp_img"
}
trap cleanup EXIT

echo "Copying current LiberNT disk image..."
cp "$source_img" "$tmp_img"

python3 - "$tmp_img" "$idb_source" "$trust_package" "$uboot_binary" <<'PY'
import hashlib
import os
import struct
import sys

image_path, multitool_path, trust_path, uboot_bin_path = sys.argv[1:]
sector_size = 512
idb_lba = 64
idb_size = 120 * 1024
uboot_lba = 16384
trust_lba = 24576
partition_size = 4 * 1024 * 1024
loader_header_size = 2048
uboot_slot_size = 1024 * 1024
uboot_slot_count = 4
uboot_load_address = 0x00800000

def fail(message):
    raise SystemExit(message)

def read_file(path):
    with open(path, "rb") as stream:
        return stream.read()

def parse_partitions(path):
    with open(path, "rb") as stream:
        stream.seek(sector_size)
        header = stream.read(sector_size)
        if header[:8] != b"EFI PART":
            fail(f"No GPT header in {path}")
        entries_lba = struct.unpack_from("<Q", header, 72)[0]
        count, entry_size = struct.unpack_from("<II", header, 80)
        if entry_size < 128 or count < 4:
            fail("Unexpected GPT partition table dimensions")
        stream.seek(entries_lba * sector_size)
        raw_entries = stream.read(count * entry_size)
    parts = {}
    for index in range(count):
        entry = raw_entries[index * entry_size:(index + 1) * entry_size]
        if entry[:16] == b"\0" * 16:
            continue
        first, last = struct.unpack_from("<QQ", entry, 32)
        name = entry[56:128].decode("utf-16le").rstrip("\0")
        parts[name] = (first, last)
    return parts

parts = parse_partitions(image_path)
expected = {
    "uboot": (uboot_lba, uboot_lba + partition_size // sector_size - 1),
    "trust": (trust_lba, trust_lba + partition_size // sector_size - 1),
    "boot": (32768, 163839),
}
for name, bounds in expected.items():
    if parts.get(name) != bounds:
        fail(f"Unexpected GPT range for {name}: {parts.get(name)!r}; expected {bounds!r}")

trust = read_file(trust_path)
uboot_bin = read_file(uboot_bin_path)
if len(trust) != partition_size:
    fail(f"trust package must be 4 MiB, got {len(trust)} bytes")
if not trust.startswith(b"BL3X"):
    fail("trust package does not have the expected RK3318 BL3X header")

if len(uboot_bin) > uboot_slot_size - loader_header_size:
    fail(f"U-Boot binary is too large for a Rockchip loader slot: {len(uboot_bin)} bytes")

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
    fail(f"Rockchip U-Boot package must be 4 MiB, got {len(uboot)} bytes")

stored_size = struct.unpack_from("<I", uboot, 20)[0]
stored_crc = struct.unpack_from("<I", uboot, 24)[0]
stored_hash_len = struct.unpack_from("<I", uboot, 28)[0]
if uboot[:8] != b"LOADER  " or uboot[loader_header_size:loader_header_size + len(uboot_bin)] != uboot_bin:
    fail("Generated U-Boot package does not contain the current U-Boot binary")
if stored_size != payload_size or stored_crc != crc or stored_hash_len != hash_len:
    fail("Generated Rockchip U-Boot header failed validation")
if uboot[:uboot_slot_size] != uboot[uboot_slot_size:2 * uboot_slot_size]:
    fail("Rockchip U-Boot loader slots do not match")

# The RK3318 miniloader (idbloader.bin) was extracted from sector 64 of the
# known-working Multitool image; the standalone Armbian idbloader is a different boot chain.
idb = read_file(multitool_path)
if len(idb) != idb_size or idb[:4] != bytes.fromhex("3b8cdcfc"):
    fail("blobs/idbloader.bin is not a valid RK3318 IDB loader")

with open(image_path, "r+b") as stream:
    for lba, payload in ((idb_lba, idb), (uboot_lba, uboot), (trust_lba, trust)):
        stream.seek(lba * sector_size)
        stream.write(payload)
    stream.flush()
    os.fsync(stream.fileno())

with open(image_path, "rb") as stream:
    for lba, expected_data, label in (
        (idb_lba, idb, "IDB loader"),
        (uboot_lba, uboot, "U-Boot"),
        (trust_lba, trust, "trust"),
    ):
        stream.seek(lba * sector_size)
        if stream.read(len(expected_data)) != expected_data:
            fail(f"Read-back verification failed for {label}")

for label, payload in (("IDB", idb), ("U-Boot", uboot), ("trust", trust)):
    print(f"{label}: {len(payload)} bytes, SHA-256 {hashlib.sha256(payload).hexdigest()}")
PY

chmod 644 "$tmp_img"
mv -f "$tmp_img" "$output_img"
trap - EXIT

echo "Created bootable SD image: $output_img"
echo "Contains the current LiberNT disk image, RK3318 IDB at LBA 64, freshly built U-Boot at LBA 16384, and trust at LBA 24576."
