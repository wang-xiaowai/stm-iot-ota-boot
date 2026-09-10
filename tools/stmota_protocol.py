# -*- coding: utf-8 -*-
"""STM32 Boot 与 ESP32-C3 之间 STMOTA 串口协议的纯编解码工具。"""

from __future__ import annotations

from typing import NamedTuple


# 这些常量必须与 User/ota_transport_protocol.h 保持一致。
PROTOCOL_VERSION = 1
TARGET_ID = 0x8A122940
MAX_IMAGE_SIZE = 0xC000
DEFAULT_CHUNK_SIZE = 256
MAX_CHUNK_SIZE = 256
CRC16_POLY = 0x1021
CRC16_INIT = 0xFFFF

INFO_COMMAND = b"AT+STMOTAINFO?\r\n"
READ_COMMAND_PREFIX = b"AT+STMOTAREAD="
BEGIN_COMMAND_PREFIX = b"AT+STMOTABEGIN="
WRITE_COMMAND_PREFIX = b"AT+STMOTAWRITE="
COMMIT_COMMAND = b"AT+STMOTACOMMIT\r\n"
INFO_RESPONSE_PREFIX = b"+STMOTAINFO:"
DATA_RESPONSE_PREFIX = b"+STMOTADATA:"
COMMIT_RESPONSE_PREFIX = b"+STMOTACOMMIT:"
RESPONSE_SUFFIX = b"\r\nOK\r\n"


class ProtocolError(ValueError):
    """收到的字节不符合 STMOTA 协议或请求越过了允许范围。"""


class FirmwareInfo(NamedTuple):
    """C3 已缓存且校验成功的 STM32 固件摘要。"""

    protocol_version: int
    target_id: int
    firmware_version: int
    total_size: int
    payload_crc32: int
    chunk_size: int


class ReadRequest(NamedTuple):
    """Boot 请求读取完整固件包中的一段连续字节。"""

    request_id: int
    offset: int
    length: int


class DataResponse(NamedTuple):
    """C3 返回的数据块；request_id 和 offset 用于防止响应串包。"""

    request_id: int
    offset: int
    payload: bytes


def _validate_uint32(value: int, field_name: str) -> None:
    if not isinstance(value, int) or value < 0 or value > 0xFFFFFFFF:
        raise ProtocolError(f"{field_name} 必须是 uint32")


def crc16_ccitt_false(data: bytes) -> int:
    """计算 CRC-16/CCITT-FALSE；逐位写法便于以后与 STM32 C 代码对照。"""

    crc = CRC16_INIT
    for byte in data:
        # 该算法不反射，所以新字节先放到 16 位 CRC 的高 8 位。
        crc ^= byte << 8
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ CRC16_POLY) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc


def validate_firmware_info(info: FirmwareInfo) -> None:
    """检查 INFO 字段是否在 STM32 和协议允许的范围内。"""

    if info.protocol_version != PROTOCOL_VERSION:
        raise ProtocolError("协议版本不支持")
    if info.target_id != TARGET_ID:
        raise ProtocolError("target ID 不匹配")
    _validate_uint32(info.firmware_version, "firmware_version")
    if info.total_size <= 0 or info.total_size > MAX_IMAGE_SIZE:
        raise ProtocolError("固件总长度越界")
    _validate_uint32(info.payload_crc32, "payload_crc32")
    if info.chunk_size <= 0 or info.chunk_size > MAX_CHUNK_SIZE:
        raise ProtocolError("建议块长度越界")


def build_info_response(info: FirmwareInfo) -> bytes:
    """模拟 C3 返回 INFO；十六进制字段使用固定宽度，便于肉眼检查日志。"""

    validate_firmware_info(info)
    line = (
        f"+STMOTAINFO:{info.protocol_version},"
        f"{info.target_id:08X},{info.firmware_version},{info.total_size},"
        f"{info.payload_crc32:08X},{info.chunk_size}\r\n"
    )
    return line.encode("ascii") + b"OK\r\n"


def parse_info_response(response: bytes) -> FirmwareInfo | None:
    """解析完整 INFO 响应；单字段0表示C3正常但没有有效固件。"""

    if not response.startswith(INFO_RESPONSE_PREFIX) or not response.endswith(b"\r\nOK\r\n"):
        raise ProtocolError("INFO 响应外层格式错误")

    fields_bytes = response[len(INFO_RESPONSE_PREFIX) : -len(b"\r\nOK\r\n")]
    if fields_bytes == b"0":
        return None
    try:
        fields = fields_bytes.decode("ascii").split(",")
        if len(fields) != 6:
            raise ProtocolError("INFO 字段数量错误")
        info = FirmwareInfo(
            protocol_version=int(fields[0], 10),
            target_id=int(fields[1], 16),
            firmware_version=int(fields[2], 10),
            total_size=int(fields[3], 10),
            payload_crc32=int(fields[4], 16),
            chunk_size=int(fields[5], 10),
        )
    except (UnicodeDecodeError, ValueError) as exc:
        raise ProtocolError("INFO 字段不是合法数字") from exc

    validate_firmware_info(info)
    return info


def build_begin_command(total_size: int) -> bytes:
    """生成清空C3缓存并开始新上传事务的命令。"""

    if total_size < 264 or total_size > MAX_IMAGE_SIZE:
        raise ProtocolError("上传固件总长度越界")
    return BEGIN_COMMAND_PREFIX + str(total_size).encode("ascii") + b"\r\n"


def build_write_command(offset: int, payload: bytes) -> bytes:
    """生成单个上传块的命令；CRC16用0x前缀十六进制传输。"""

    _validate_uint32(offset, "offset")
    if not payload or len(payload) > MAX_CHUNK_SIZE:
        raise ProtocolError("上传块长度必须位于1~256")
    if offset >= MAX_IMAGE_SIZE or len(payload) > MAX_IMAGE_SIZE - offset:
        raise ProtocolError("上传块越过固件缓存范围")
    crc = crc16_ccitt_false(payload)
    return f"AT+STMOTAWRITE={offset},{len(payload)},0x{crc:04X}\r\n".encode("ascii")


def parse_commit_response(response: bytes) -> tuple[int, int, int]:
    """解析COMMIT成功摘要：(firmware_version,total_size,payload_crc32)。"""

    if not response.startswith(COMMIT_RESPONSE_PREFIX) or not response.endswith(RESPONSE_SUFFIX):
        raise ProtocolError("COMMIT 响应外层格式错误")
    fields_bytes = response[len(COMMIT_RESPONSE_PREFIX) : -len(RESPONSE_SUFFIX)]
    try:
        fields = fields_bytes.decode("ascii").split(",")
        if len(fields) != 3:
            raise ProtocolError("COMMIT 字段数量错误")
        version = int(fields[0], 10)
        total_size = int(fields[1], 10)
        payload_crc32 = int(fields[2], 16)
    except (UnicodeDecodeError, ValueError) as exc:
        raise ProtocolError("COMMIT 字段不是合法数字") from exc
    _validate_uint32(version, "firmware_version")
    _validate_uint32(payload_crc32, "payload_crc32")
    if total_size < 264 or total_size > MAX_IMAGE_SIZE:
        raise ProtocolError("COMMIT 固件总长度越界")
    return version, total_size, payload_crc32


def validate_read_range(request: ReadRequest, total_size: int | None = None) -> None:
    """验证 READ 范围；使用减法比较，等价于在 C 端避免 offset+length 溢出。"""

    _validate_uint32(request.request_id, "request_id")
    _validate_uint32(request.offset, "offset")
    if request.length <= 0 or request.length > MAX_CHUNK_SIZE:
        raise ProtocolError("块长度必须位于 1~256")

    if total_size is not None:
        if total_size <= 0 or total_size > MAX_IMAGE_SIZE:
            raise ProtocolError("固件总长度越界")
        if request.offset >= total_size or request.length > total_size - request.offset:
            raise ProtocolError("READ 请求越过固件范围")


def build_read_command(request_id: int, offset: int, length: int) -> bytes:
    """生成 Boot 将来发送的 READ 文本命令。"""

    request = ReadRequest(request_id, offset, length)
    validate_read_range(request)
    return f"AT+STMOTAREAD={request_id},{offset},{length}\r\n".encode("ascii")


def parse_read_command(command: bytes) -> ReadRequest:
    """供 Python 模拟 C3 使用：解析 Boot 发来的 READ 命令。"""

    if not command.startswith(READ_COMMAND_PREFIX) or not command.endswith(b"\r\n"):
        raise ProtocolError("READ 命令格式错误")
    fields_bytes = command[len(READ_COMMAND_PREFIX) : -2]
    try:
        fields = fields_bytes.decode("ascii").split(",")
        if len(fields) != 3:
            raise ProtocolError("READ 字段数量错误")
        request = ReadRequest(*(int(field, 10) for field in fields))
    except (UnicodeDecodeError, ValueError) as exc:
        raise ProtocolError("READ 字段不是合法十进制数字") from exc

    validate_read_range(request)
    return request


def build_data_response(request_id: int, offset: int, payload: bytes) -> bytes:
    """生成“文本头 + 定长二进制 + OK”响应，CRC16 只覆盖二进制数据。"""

    request = ReadRequest(request_id, offset, len(payload))
    validate_read_range(request)
    block_crc = crc16_ccitt_false(payload)
    header = (
        f"+STMOTADATA:{request_id},{offset},{len(payload)},{block_crc:04X}\r\n"
    ).encode("ascii")
    return header + payload + RESPONSE_SUFFIX


def parse_data_response(
    response: bytes,
    *,
    expected_request_id: int | None = None,
    expected_offset: int | None = None,
) -> DataResponse:
    """
    解析 C3 数据响应。

    关键点是只在最前面寻找一次 CRLF，随后严格按 length 截取二进制；绝不能在
    payload 内搜索 ``OK`` 或换行，因为固件代码本身可以包含任意字节。
    """

    header_end = response.find(b"\r\n")
    if header_end < 0:
        raise ProtocolError("DATA 文本头被截断")

    header = response[:header_end]
    if not header.startswith(DATA_RESPONSE_PREFIX):
        raise ProtocolError("DATA 响应前缀错误")
    try:
        fields = header[len(DATA_RESPONSE_PREFIX) :].decode("ascii").split(",")
        if len(fields) != 4:
            raise ProtocolError("DATA 字段数量错误")
        request_id = int(fields[0], 10)
        offset = int(fields[1], 10)
        length = int(fields[2], 10)
        block_crc = int(fields[3], 16)
    except (UnicodeDecodeError, ValueError) as exc:
        raise ProtocolError("DATA 字段不是合法数字") from exc

    request = ReadRequest(request_id, offset, length)
    validate_read_range(request)
    payload_start = header_end + 2
    payload_end = payload_start + length
    expected_total = payload_end + len(RESPONSE_SUFFIX)
    if len(response) != expected_total:
        raise ProtocolError("DATA 响应长度错误或二进制被截断")
    if response[payload_end:] != RESPONSE_SUFFIX:
        raise ProtocolError("DATA 响应结尾错误")

    payload = response[payload_start:payload_end]
    if crc16_ccitt_false(payload) != block_crc:
        raise ProtocolError("DATA 块 CRC16 错误")
    if expected_request_id is not None and request_id != expected_request_id:
        raise ProtocolError("DATA request_id 与请求不一致")
    if expected_offset is not None and offset != expected_offset:
        raise ProtocolError("DATA offset 与请求不一致")

    return DataResponse(request_id, offset, payload)
