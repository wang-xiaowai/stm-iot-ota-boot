# -*- coding: utf-8 -*-
"""STM32 OTA 事务页的电脑端格式模型，用于模拟撕裂写和断电恢复。"""

from __future__ import annotations

import binascii
import struct
from enum import IntEnum
from typing import NamedTuple


PAGE_SIZE = 0x400
RECORD_SIZE = 32
SLOT_COUNT = PAGE_SIZE // RECORD_SIZE

RECORD_MAGIC = 0x4A4C5458
RECORD_SCHEMA = 1
COMMIT_MAGIC = 0xA55A3CC3
MIN_TOTAL_SIZE = 0x100 + 8
MAX_TOTAL_SIZE = 0xC000

MAGIC_OFFSET = 0
SCHEMA_OFFSET = 4
STATE_OFFSET = 6
SEQUENCE_OFFSET = 8
FIRMWARE_VERSION_OFFSET = 12
TOTAL_SIZE_OFFSET = 16
PAYLOAD_CRC32_OFFSET = 20
RECORD_CRC32_OFFSET = 24
COMMIT_OFFSET = 28


class State(IntEnum):
    """只把会影响 Boot 启动决策的持久状态写入事务页。"""

    WRITING = 1
    VERIFYING = 2
    VALID = 3


class TransactionInfo(NamedTuple):
    state: State
    sequence: int
    firmware_version: int
    total_size: int
    payload_crc32: int


def _crc32(data: bytes) -> int:
    """与固件头相同的 CRC-32/ISO-HDLC。"""

    return binascii.crc32(data) & 0xFFFFFFFF


def _validate_info(info: TransactionInfo) -> None:
    if info.state not in (State.WRITING, State.VERIFYING, State.VALID):
        raise ValueError("事务状态非法")
    for name, value in (
        ("sequence", info.sequence),
        ("firmware_version", info.firmware_version),
        ("payload_crc32", info.payload_crc32),
    ):
        if value < 0 or value > 0xFFFFFFFF:
            raise ValueError(f"{name} 超过 uint32")
    # 一个可启动的升级包至少要包含 256 字节包头，以及向量表最前面的
    # MSP（主栈指针）和复位入口两个 32 位数，因此最小长度是 256 + 8 字节。
    if info.total_size < MIN_TOTAL_SIZE or info.total_size > MAX_TOTAL_SIZE:
        raise ValueError("total_size 越界")


def encode_record(info: TransactionInfo) -> bytes:
    """编码一条完整记录；commit 位于最后 4 字节，实际烧写时也必须最后写。"""

    _validate_info(info)
    record = bytearray(b"\xFF" * RECORD_SIZE)
    struct.pack_into("<I", record, MAGIC_OFFSET, RECORD_MAGIC)
    struct.pack_into("<H", record, SCHEMA_OFFSET, RECORD_SCHEMA)
    struct.pack_into("<H", record, STATE_OFFSET, int(info.state))
    struct.pack_into("<I", record, SEQUENCE_OFFSET, info.sequence)
    struct.pack_into("<I", record, FIRMWARE_VERSION_OFFSET, info.firmware_version)
    struct.pack_into("<I", record, TOTAL_SIZE_OFFSET, info.total_size)
    struct.pack_into("<I", record, PAYLOAD_CRC32_OFFSET, info.payload_crc32)
    struct.pack_into("<I", record, RECORD_CRC32_OFFSET, _crc32(record[:RECORD_CRC32_OFFSET]))
    struct.pack_into("<I", record, COMMIT_OFFSET, COMMIT_MAGIC)
    return bytes(record)


def decode_record(record: bytes) -> TransactionInfo | None:
    """只承认 magic、格式、CRC 和最终 commit 全部正确的记录。"""

    if len(record) != RECORD_SIZE:
        return None
    if struct.unpack_from("<I", record, COMMIT_OFFSET)[0] != COMMIT_MAGIC:
        return None
    if struct.unpack_from("<I", record, MAGIC_OFFSET)[0] != RECORD_MAGIC:
        return None
    if struct.unpack_from("<H", record, SCHEMA_OFFSET)[0] != RECORD_SCHEMA:
        return None
    if struct.unpack_from("<I", record, RECORD_CRC32_OFFSET)[0] != _crc32(
        record[:RECORD_CRC32_OFFSET]
    ):
        return None

    try:
        info = TransactionInfo(
            state=State(struct.unpack_from("<H", record, STATE_OFFSET)[0]),
            sequence=struct.unpack_from("<I", record, SEQUENCE_OFFSET)[0],
            firmware_version=struct.unpack_from("<I", record, FIRMWARE_VERSION_OFFSET)[0],
            total_size=struct.unpack_from("<I", record, TOTAL_SIZE_OFFSET)[0],
            payload_crc32=struct.unpack_from("<I", record, PAYLOAD_CRC32_OFFSET)[0],
        )
        _validate_info(info)
    except (ValueError, struct.error):
        return None
    return info


def scan_latest(page: bytes) -> TransactionInfo | None:
    """扫描整个 1KB 页，忽略撕裂记录，选择 sequence 最大的有效记录。"""

    if len(page) != PAGE_SIZE:
        raise ValueError("事务页长度必须为 1KB")
    latest = None
    for slot in range(SLOT_COUNT):
        start = slot * RECORD_SIZE
        info = decode_record(page[start : start + RECORD_SIZE])
        if info is not None and (latest is None or info.sequence > latest.sequence):
            latest = info
    return latest


def find_first_erased_slot(page: bytes) -> int | None:
    """撕裂写槽不能再次编程，只能跳到后面仍为全 0xFF 的空槽。"""

    if len(page) != PAGE_SIZE:
        raise ValueError("事务页长度必须为 1KB")
    erased = b"\xFF" * RECORD_SIZE
    for slot in range(SLOT_COUNT):
        start = slot * RECORD_SIZE
        if page[start : start + RECORD_SIZE] == erased:
            return slot
    return None


def program_record_prefix(
    page: bytearray,
    slot: int,
    record: bytes,
    written_halfwords: int,
) -> None:
    """
    模拟 STM32 每次写 16 位半字，并在指定次数后断电。

    使用按位与模拟 Flash 只能从 1 写成 0；这样测试不会错误地允许覆盖撕裂槽。
    """

    if len(page) != PAGE_SIZE or len(record) != RECORD_SIZE:
        raise ValueError("页或记录长度错误")
    if slot < 0 or slot >= SLOT_COUNT:
        raise ValueError("slot 越界")
    if written_halfwords < 0 or written_halfwords > RECORD_SIZE // 2:
        raise ValueError("written_halfwords 越界")

    start = slot * RECORD_SIZE
    byte_count = written_halfwords * 2
    for index in range(byte_count):
        page[start + index] &= record[index]
