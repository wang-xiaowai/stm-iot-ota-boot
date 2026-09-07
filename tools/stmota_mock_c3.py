# -*- coding: utf-8 -*-
"""用电脑串口模拟 ESP32-C3 的 STM32 固件缓存与 STMOTA 应答。"""

from __future__ import annotations

import argparse
from pathlib import Path
import sys


# 直接运行本文件时，Python 默认只把 tools 目录加入搜索路径；把项目根目录补进去，
# 才能用同一种 ``tools.xxx`` 写法同时支持命令行运行和 unittest 导入。
if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from tools import package_stm32_firmware as packer
from tools import stmota_protocol as protocol


class MockC3Cache:
    """
    不依赖串口的“假 C3”核心。

    把命令处理与串口读写分开后，绝大多数协议错误可以先跑单元测试；真机阶段
    只剩下波特率、接线和超时这些必须依赖硬件的问题。
    """

    def __init__(
        self,
        image: bytes,
        *,
        drop_once_offset: int | None = None,
        corrupt_crc_once_offset: int | None = None,
        stop_at_offset: int | None = None,
    ) -> None:
        # 构造模拟缓存前先验证完整固件。损坏文件绝不能被报告成 READY。
        image_info = packer.parse_and_validate_package(image)
        self.image = image
        self.info = protocol.FirmwareInfo(
            protocol_version=protocol.PROTOCOL_VERSION,
            target_id=image_info["target_id"],
            firmware_version=image_info["version"],
            total_size=image_info["total_size"],
            payload_crc32=image_info["payload_crc32"],
            chunk_size=protocol.DEFAULT_CHUNK_SIZE,
        )

        # 下面三个选项只用于故障测试，正常运行时都为 None。
        self.drop_once_offset = drop_once_offset
        self.corrupt_crc_once_offset = corrupt_crc_once_offset
        self.stop_at_offset = stop_at_offset
        self._drop_already_used = False
        self._corrupt_already_used = False

    @staticmethod
    def _corrupt_crc_text(response: bytes) -> bytes:
        """只改 DATA 头中 CRC16 的一个十六进制字符，不改固件 payload。"""

        header_end = response.find(b"\r\n")
        if header_end <= 0:
            raise AssertionError("内部生成的 DATA 响应没有 CRLF")
        damaged = bytearray(response)
        # CRC16 是文本头最后 4 个字符；翻转最后一位即可稳定制造校验失败。
        damaged[header_end - 1] = ord("1") if damaged[header_end - 1] != ord("1") else ord("0")
        return bytes(damaged)

    def handle_command(self, command: bytes) -> bytes | None:
        """
        处理一条以 CRLF 结尾的命令。

        返回 None 表示故意模拟“C3 没有响应”；返回 ERROR 表示命令已收到但参数非法。
        """

        if command == protocol.INFO_COMMAND:
            return protocol.build_info_response(self.info)

        try:
            request = protocol.parse_read_command(command)
            protocol.validate_read_range(request, total_size=len(self.image))
        except protocol.ProtocolError:
            return b"ERROR\r\n"

        # 从 stop_at_offset 开始永久不响应，用来模拟 C3 掉电或串口断线。
        if self.stop_at_offset is not None and request.offset >= self.stop_at_offset:
            return None

        # 第一次命中指定 offset 时丢包；Boot 重试同一 offset 后应恢复正常。
        if request.offset == self.drop_once_offset and not self._drop_already_used:
            self._drop_already_used = True
            return None

        payload = self.image[request.offset : request.offset + request.length]
        response = protocol.build_data_response(
            request_id=request.request_id,
            offset=request.offset,
            payload=payload,
        )

        # 第一次命中指定 offset 时制造错误 CRC，第二次必须返回完全正确的数据。
        if request.offset == self.corrupt_crc_once_offset and not self._corrupt_already_used:
            self._corrupt_already_used = True
            return self._corrupt_crc_text(response)
        return response


def _parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True, help="与 STM32 Boot 相连的串口，例如 COM4")
    parser.add_argument("--baud", type=int, default=115200, help="串口波特率，默认 115200")
    parser.add_argument("--bin", dest="bin_path", required=True, type=Path, help="完整 STM32 固件包")
    parser.add_argument("--drop-once-offset", type=int, help="指定 offset 的第一次响应故意丢弃")
    parser.add_argument("--corrupt-crc-once-offset", type=int, help="指定 offset 的第一次响应故意返回错误 CRC16")
    parser.add_argument("--stop-at-offset", type=int, help="到达该 offset 后永久不响应，模拟 C3 掉电")
    return parser.parse_args()


def main() -> int:
    args = _parse_args()
    image = args.bin_path.read_bytes()
    mock = MockC3Cache(
        image,
        drop_once_offset=args.drop_once_offset,
        corrupt_crc_once_offset=args.corrupt_crc_once_offset,
        stop_at_offset=args.stop_at_offset,
    )

    # pyserial 只在真机运行入口导入，单元测试协议核心时不要求串口存在。
    import serial

    print(
        f"模拟 C3 已加载：version={mock.info.firmware_version}, "
        f"size={mock.info.total_size}, payload_crc32=0x{mock.info.payload_crc32:08X}"
    )
    print(f"等待 STM32 请求：{args.port} @ {args.baud}，按 Ctrl+C 结束")

    with serial.Serial(args.port, args.baud, timeout=0.2) as uart:
        try:
            while True:
                command = uart.read_until(b"\r\n")
                if not command:
                    continue

                # 日志只打印命令文本和区间，不打印固件二进制内容。
                printable = command.decode("ascii", errors="replace").strip()
                response = mock.handle_command(command)
                if response is None:
                    print(f"故障注入：不响应 {printable}")
                    continue

                uart.write(response)
                uart.flush()
                if command == protocol.INFO_COMMAND:
                    print("INFO -> OK")
                else:
                    try:
                        request = protocol.parse_read_command(command)
                        print(
                            f"READ id={request.request_id} offset={request.offset} "
                            f"length={request.length} -> 已响应"
                        )
                    except protocol.ProtocolError:
                        print(f"非法命令 -> ERROR：{printable}")
        except KeyboardInterrupt:
            print("\n模拟 C3 已停止")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
