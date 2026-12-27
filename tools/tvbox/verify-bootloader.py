# PROJECT: LiberNT TV box boot media
# LICENSE: GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE: Verify chain image formats and link addresses.
# COPYRIGHT: Copyright 2026 LiberNT contributors
import struct
import sys
import zlib
from pathlib import Path


def require(condition, message):
    if not condition:
        raise SystemExit(message)


def uimage(path, image_type, address):
    data = path.read_bytes()
    require(len(data) > 64, f"{path}: missing legacy image header or payload")
    header, payload = data[:64], data[64:]
    magic, hcrc, _, size, load, entry, dcrc, os_id, arch, kind, compression = (
        struct.unpack_from(">7I4B", header)
    )
    require(magic == 0x27051956 and (os_id, arch, kind, compression) == (5, 22, image_type, 0),
            f"{path}: unexpected legacy image format")
    require(load == entry == address, f"{path}: incorrect load or entry address")
    require(size == len(payload) and dcrc == zlib.crc32(payload),
            f"{path}: invalid payload size or CRC")
    require(hcrc == zlib.crc32(header[:4] + bytes(4) + header[8:]),
            f"{path}: invalid header CRC")
    return payload


soc, out, elf, binary = sys.argv[1:]
out = Path(out)
address = {"rk3318": 0x800000, "s905x3": 0x1000000, "s905x4": 0x10000000}[soc]
with open(elf, "rb") as stream:
    header = stream.read(64)
require(header.startswith(b"\x7fELF\x02\x01") and struct.unpack_from("<H", header, 18)[0] == 183,
        "Expected a little-endian AArch64 U-Boot ELF")
require(struct.unpack_from("<Q", header, 24)[0] == address, "Incorrect U-Boot link entry address")
data = Path(binary).read_bytes()
require(data, "Empty U-Boot binary")

if soc == "rk3318":
    require(len(data) <= 1024 * 1024 - 2048, "U-Boot exceeds the miniloader slot")
    chain = uimage(out / "LiberNT-H96-Max-V11-U-Boot-Chain.uImage", 2, address)
    require(chain == data == (out / "u-boot-dtb.bin").read_bytes(), "Mismatched RK3318 payload")
else:
    script = uimage(out / "aml_autoscript", 6, 0)
    size, terminator = struct.unpack_from(">II", script)
    require(terminator == 0 and 0 < size <= len(script) - 8, "Invalid autoscript payload")
    script = script[8:8 + size]
    require(b"0x30000000 esp.img" in script, "Autoscript must preload the RAM ESP")
    if soc == "s905x3":
        require(b"0x1000000 u-boot.bin" in script and b"go 0x1000000" in script,
                "Invalid X3 chain addresses")
        require(data == (out / "u-boot.bin").read_bytes(), "Mismatched X3 payload")
    else:
        require(b"0x3080000 x4-chain.uImage" in script and b"bootm 0x3080000" in script,
                "Invalid X4 chain addresses")
        require(0 < script.find(b"setenv display_bpp 32\n") < script.find(b"osd open\n") and
                0 < script.find(b"setenv display_color_index 32\n") < script.find(b"osd open\n"),
                "The X4 screen must be 32-bit before it is opened")
        require(uimage(out / "x4-chain.uImage", 2, address) == data, "Mismatched X4 payload")
