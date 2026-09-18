# -*- coding: utf-8 -*-
"""通过ESP-AT串口把STM32完整升级包缓存到ESP32-C3并回读验证。"""

from __future__ import annotations

import argparse
import time
from pathlib import Path

import serial

import upgrade_send
from tools import stmota_protocol as protocol


PORT = "COM4"
BAUD = upgrade_send.BAUD
BIN_PATH = upgrade_send.BIN_PATH
CHUNK_SIZE = protocol.DEFAULT_CHUNK_SIZE
BLOCK_RETRIES = 3
TRANSACTION_ATTEMPTS = 2


class AtError(RuntimeError):
    """ESP-AT超时、拒绝命令或返回了不符合协议的数据。"""


class AtTransport:
    def __init__(self, ser):
        self.ser = ser

    def _read_byte_until(self, deadline: float) -> bytes:
        while time.monotonic() < deadline:
            data = self.ser.read(1)
            if data:
                return data
        return b""

    def _readline_until(self, deadline: float) -> bytes:
        line = bytearray()
        while time.monotonic() < deadline:
            byte = self._read_byte_until(deadline)
            if not byte:
                break
            line += byte
            if line.endswith(b"\r\n"):
                return bytes(line)
        return bytes(line)

    def _read_exact(self, length: int, deadline: float) -> bytes:
        data = bytearray()
        while len(data) < length and time.monotonic() < deadline:
            chunk = self.ser.read(length - len(data))
            if chunk:
                data += chunk
        if len(data) != length:
            raise AtError(f"二进制响应被截断：期望{length}字节，收到{len(data)}字节")
        return bytes(data)

    def _prepare_command(self, command: bytes) -> None:
        self.ser.reset_input_buffer()
        self.ser.write(command)
        self.ser.flush()

    def command(self, command: bytes, timeout: float = 8.0) -> tuple[list[bytes], bytes]:
        """发送普通文本命令，忽略echo/busy，返回业务行和最终结果行。"""

        self._prepare_command(command)
        deadline = time.monotonic() + timeout
        response_lines: list[bytes] = []
        while time.monotonic() < deadline:
            line = self._readline_until(deadline)
            stripped = line.strip()
            if not stripped:
                continue
            if stripped in (b"OK", b"ERROR", b"SEND OK", b"SEND FAIL"):
                return response_lines, stripped
            if stripped.startswith(b"+"):
                response_lines.append(stripped + b"\r\n")
        raise AtError(f"等待命令结果超时：{command!r}")

    def write_block(self, offset: int, payload: bytes) -> bool:
        command = protocol.build_write_command(offset, payload)
        self._prepare_command(command)
        deadline = time.monotonic() + 8.0
        seen = bytearray()
        while time.monotonic() < deadline:
            byte = self._read_byte_until(deadline)
            if not byte:
                break
            seen += byte
            if byte == b">":
                self.ser.write(payload)
                self.ser.flush()
                _, terminal = self._read_terminal(timeout=8.0)
                return terminal == b"SEND OK"
            if b"\r\nERROR\r\n" in seen or b"\r\nSEND FAIL\r\n" in seen:
                return False
        raise AtError(f"等待WRITE输入提示符超时，offset={offset}")

    def _read_terminal(self, timeout: float) -> tuple[list[bytes], bytes]:
        deadline = time.monotonic() + timeout
        lines: list[bytes] = []
        while time.monotonic() < deadline:
            line = self._readline_until(deadline)
            stripped = line.strip()
            if not stripped:
                continue
            if stripped in (b"OK", b"ERROR", b"SEND OK", b"SEND FAIL"):
                return lines, stripped
            if stripped.startswith(b"+"):
                lines.append(stripped + b"\r\n")
        raise AtError("等待AT最终结果超时")

    def read_block(self, request_id: int, offset: int, length: int) -> bytes:
        command = protocol.build_read_command(request_id, offset, length)
        self._prepare_command(command)
        deadline = time.monotonic() + 8.0
        while time.monotonic() < deadline:
            line = self._readline_until(deadline)
            stripped = line.strip()
            if stripped in (b"ERROR", b"SEND FAIL"):
                raise AtError(f"READ被C3拒绝，offset={offset}")
            if line.startswith(protocol.DATA_RESPONSE_PREFIX):
                try:
                    fields = line[len(protocol.DATA_RESPONSE_PREFIX) : -2].decode("ascii").split(",")
                    response_length = int(fields[2], 10)
                except (UnicodeDecodeError, ValueError, IndexError) as exc:
                    raise AtError("READ文本头格式错误") from exc
                tail = self._read_exact(response_length + len(protocol.RESPONSE_SUFFIX), deadline)
                parsed = protocol.parse_data_response(
                    line + tail,
                    expected_request_id=request_id,
                    expected_offset=offset,
                )
                return parsed.payload
        raise AtError(f"等待READ响应超时，offset={offset}")


def _single_response(lines: list[bytes], prefix: bytes, terminal: bytes) -> bytes:
    matching = [line for line in lines if line.startswith(prefix)]
    if terminal != b"OK" or len(matching) != 1:
        raise AtError(f"响应错误：terminal={terminal!r}, lines={lines!r}")
    return matching[0] + b"OK\r\n"


def upload_once(at: AtTransport, image: bytes) -> None:
    _, terminal = at.command(protocol.build_begin_command(len(image)))
    if terminal != b"OK":
        raise AtError("C3拒绝BEGIN")

    offset = 0
    block_index = 0
    while offset < len(image):
        payload = image[offset : offset + CHUNK_SIZE]
        for attempt in range(BLOCK_RETRIES + 1):
            try:
                if at.write_block(offset, payload):
                    break
            except AtError:
                if attempt == BLOCK_RETRIES:
                    raise
            if attempt == BLOCK_RETRIES:
                raise AtError(f"WRITE失败，offset={offset}")
        offset += len(payload)
        block_index += 1
        if block_index % 16 == 0 or offset == len(image):
            print(f"  上传 {offset}/{len(image)} 字节")


def verify_commit_and_info(at: AtTransport, expected: dict[str, int]) -> None:
    lines, terminal = at.command(protocol.COMMIT_COMMAND)
    commit = protocol.parse_commit_response(
        _single_response(lines, protocol.COMMIT_RESPONSE_PREFIX, terminal)
    )
    expected_commit = (
        expected["version"],
        expected["total_size"],
        expected["payload_crc32"],
    )
    if commit != expected_commit:
        raise AtError(f"COMMIT摘要不一致：C3={commit}，本地={expected_commit}")

    lines, terminal = at.command(protocol.INFO_COMMAND)
    info = protocol.parse_info_response(
        _single_response(lines, protocol.INFO_RESPONSE_PREFIX, terminal)
    )
    expected_info = protocol.FirmwareInfo(
        protocol.PROTOCOL_VERSION,
        expected["target_id"],
        expected["version"],
        expected["total_size"],
        expected["payload_crc32"],
        protocol.DEFAULT_CHUNK_SIZE,
    )
    if info != expected_info:
        raise AtError(f"INFO摘要不一致：C3={info}，本地={expected_info}")


def read_back_image(at: AtTransport, total_size: int) -> bytes:
    image = bytearray()
    request_id = 0
    while len(image) < total_size:
        length = min(CHUNK_SIZE, total_size - len(image))
        image += at.read_block(request_id, len(image), length)
        request_id += 1
        if request_id % 16 == 0 or len(image) == total_size:
            print(f"  回读 {len(image)}/{total_size} 字节")
    return bytes(image)


def load_input_image(
    bin_path: str | None,
    package_path: str | None,
    version: int = upgrade_send.VERSION,
) -> tuple[bytes, dict[str, int], str]:
    """Load exactly one input kind and never wrap an existing OTA package twice."""

    if package_path is not None:
        image = Path(package_path).read_bytes()
        info = upgrade_send.parse_and_validate_package(image)
        return image, info, f"完整 OTA 包: {package_path}"

    payload_path = BIN_PATH if bin_path is None else bin_path
    image, info = upgrade_send.load_firmware_image(payload_path, version)
    return image, info, f"App payload: {payload_path}"


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", default=PORT, help="ESP32-C3独立AT串口，默认COM4")
    parser.add_argument("--baud", default=BAUD, type=int)
    inputs = parser.add_mutually_exclusive_group()
    inputs.add_argument("--bin", dest="bin_path", help="原始 App payload bin")
    inputs.add_argument("--package", dest="package_path", help="已带 256 字节头的完整 OTA 包")
    return parser.parse_args()


def main() -> int:
    args = parse_args()
    image, info, source = load_input_image(args.bin_path, args.package_path)
    print(source)
    print(f"版本: {info['version']}，完整包: {info['total_size']} 字节")
    print(f"payload CRC32: 0x{info['payload_crc32']:08X}")

    try:
        ser = serial.Serial(args.port, args.baud, timeout=0.1)
    except Exception as exc:
        raise AtError(f"打开串口失败：{exc}") from exc

    try:
        at = AtTransport(ser)
        for transaction in range(1, TRANSACTION_ATTEMPTS + 1):
            try:
                print(f"开始上传事务 {transaction}/{TRANSACTION_ATTEMPTS}")
                upload_once(at, image)
                verify_commit_and_info(at, info)
                break
            except (AtError, protocol.ProtocolError) as exc:
                if transaction == TRANSACTION_ATTEMPTS:
                    raise
                print(f"事务失败，将从BEGIN重试：{exc}")
                time.sleep(5.2)

        print("开始逐块回读校验")
        readback = read_back_image(at, len(image))
        if readback != image:
            raise AtError("C3回读固件与本地完整包不一致")
        print("STMOTA上传、COMMIT、INFO和完整回读全部通过")
        return 0
    finally:
        ser.close()


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (AtError, protocol.ProtocolError, upgrade_send.ImageFormatError) as exc:
        print(f"STMOTA失败：{exc}")
        raise SystemExit(1)
