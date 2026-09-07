# -*- coding: utf-8 -*-
"""生成并校验 STM32 单 App 区 OTA 固件包。"""

from __future__ import annotations

import argparse
import binascii
import struct
from pathlib import Path


# 这些常量必须与 User/ota_image.h 保持一致；修改格式时要同时修改两端并更新测试。
FW_MAGIC = 0x4A4C4657
HEADER_VERSION = 1
HEADER_SIZE = 0x100
MAX_TOTAL_SIZE = 0xC000
MAX_PAYLOAD_SIZE = MAX_TOTAL_SIZE - HEADER_SIZE
TARGET_NAME = "stm32f103c8-dashboard-v1"
TARGET_ID = binascii.crc32(TARGET_NAME.encode("utf-8")) & 0xFFFFFFFF

MAGIC_OFFSET = 0
HEADER_VERSION_OFFSET = 4
HEADER_SIZE_OFFSET = 6
TARGET_ID_OFFSET = 8
FW_VERSION_OFFSET = 12
PAYLOAD_SIZE_OFFSET = 16
PAYLOAD_CRC32_OFFSET = 20
HEADER_CRC32_OFFSET = 252


class ImageFormatError(ValueError):
    """固件包字段、长度或校验不符合约定。"""


def crc32_iso_hdlc(data: bytes) -> int:
    """与 Boot 中 0xEDB88320 反射算法一致的 CRC-32/ISO-HDLC。"""
    return binascii.crc32(data) & 0xFFFFFFFF


def build_header(payload: bytes, version: int) -> bytes:
    """根据 App 原始二进制和版本号，生成固定 256 字节的固件头。"""

    # 先拒绝明显错误的输入，避免生成“格式正确但根本无法运行”的升级包。
    if not payload:
        raise ImageFormatError("payload 不能为空")
    if len(payload) > MAX_PAYLOAD_SIZE:
        raise ImageFormatError(
            f"payload 为 {len(payload)} 字节，超过上限 {MAX_PAYLOAD_SIZE} 字节"
        )
    if version < 0 or version > 0xFFFFFFFF:
        raise ImageFormatError("version 必须位于 uint32 范围")

    # 未使用区域保持擦除态 0xFF，便于以后只通过 header_version 扩展格式。
    header = bytearray(b"\xFF" * HEADER_SIZE)
    # “<”表示小端；I 是 32 位无符号整数，H 是 16 位无符号整数。
    struct.pack_into("<I", header, MAGIC_OFFSET, FW_MAGIC)
    struct.pack_into("<H", header, HEADER_VERSION_OFFSET, HEADER_VERSION)
    struct.pack_into("<H", header, HEADER_SIZE_OFFSET, HEADER_SIZE)
    struct.pack_into("<I", header, TARGET_ID_OFFSET, TARGET_ID)
    struct.pack_into("<I", header, FW_VERSION_OFFSET, version)
    struct.pack_into("<I", header, PAYLOAD_SIZE_OFFSET, len(payload))
    struct.pack_into("<I", header, PAYLOAD_CRC32_OFFSET, crc32_iso_hdlc(payload))
    struct.pack_into(
        "<I",
        header,
        HEADER_CRC32_OFFSET,
        crc32_iso_hdlc(bytes(header[:HEADER_CRC32_OFFSET])),
    )
    return bytes(header)


def build_package(payload: bytes, version: int) -> bytes:
    """最终文件就是“256 字节固件头 + AC6 生成的原始 App bin”。"""
    return build_header(payload, version) + payload


def parse_and_validate_package(image: bytes) -> dict[str, int]:
    """完整复查固件包；发送前调用它，可以尽早发现拿错文件或文件损坏。"""

    if len(image) < HEADER_SIZE:
        raise ImageFormatError("固件包短于 256 字节头")

    magic = struct.unpack_from("<I", image, MAGIC_OFFSET)[0]
    header_version = struct.unpack_from("<H", image, HEADER_VERSION_OFFSET)[0]
    header_size = struct.unpack_from("<H", image, HEADER_SIZE_OFFSET)[0]
    target_id = struct.unpack_from("<I", image, TARGET_ID_OFFSET)[0]
    firmware_version = struct.unpack_from("<I", image, FW_VERSION_OFFSET)[0]
    payload_size = struct.unpack_from("<I", image, PAYLOAD_SIZE_OFFSET)[0]
    payload_crc32 = struct.unpack_from("<I", image, PAYLOAD_CRC32_OFFSET)[0]
    header_crc32 = struct.unpack_from("<I", image, HEADER_CRC32_OFFSET)[0]

    if magic != FW_MAGIC:
        raise ImageFormatError("固件 magic 错误")
    if header_version != HEADER_VERSION:
        raise ImageFormatError("不支持的固件头版本")
    if header_size != HEADER_SIZE:
        raise ImageFormatError("固件头长度错误")
    if target_id != TARGET_ID:
        raise ImageFormatError("固件目标型号错误")
    if payload_size == 0 or payload_size > MAX_PAYLOAD_SIZE:
        raise ImageFormatError("payload 长度越界")
    if len(image) != HEADER_SIZE + payload_size:
        raise ImageFormatError("文件长度与固件头不一致")

    # 固件头 CRC 不包含最后存放 CRC 自身的 4 字节，避免循环依赖。
    calculated_header_crc = crc32_iso_hdlc(image[:HEADER_CRC32_OFFSET])
    if calculated_header_crc != header_crc32:
        raise ImageFormatError("固件头 CRC32 错误")

    # payload CRC 只校验真正的 App 程序，不包括前面的固件头。
    payload = image[HEADER_SIZE:]
    calculated_payload_crc = crc32_iso_hdlc(payload)
    if calculated_payload_crc != payload_crc32:
        raise ImageFormatError("payload CRC32 错误")

    return {
        "version": firmware_version,
        "payload_size": payload_size,
        "total_size": len(image),
        "target_id": target_id,
        "payload_crc32": payload_crc32,
        "header_crc32": header_crc32,
    }


def _parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", required=True, type=Path, help="AC6 payload bin")
    parser.add_argument("--output", required=True, type=Path, help="完整 OTA 固件包")
    parser.add_argument("--version", required=True, type=int, help="uint32 固件版本")
    return parser.parse_args()


def main() -> int:
    args = _parse_args()
    payload = args.input.read_bytes()
    image = build_package(payload, args.version)
    info = parse_and_validate_package(image)

    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(image)
    print(f"target: {TARGET_NAME} (0x{TARGET_ID:08X})")
    print(f"version: {info['version']}")
    print(f"payload: {info['payload_size']} bytes")
    print(f"package: {info['total_size']} bytes")
    print(f"payload CRC32: 0x{info['payload_crc32']:08X}")
    print(f"header CRC32: 0x{info['header_crc32']:08X}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
