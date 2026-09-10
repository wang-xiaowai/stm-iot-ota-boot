import importlib.util
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
MODULE_PATH = ROOT / "tools" / "stmota_protocol.py"
SPEC = importlib.util.spec_from_file_location("stmota_protocol", MODULE_PATH)
protocol = importlib.util.module_from_spec(SPEC)
assert SPEC.loader is not None
SPEC.loader.exec_module(protocol)


class StmOtaProtocolTests(unittest.TestCase):
    """先在电脑上验证协议字节，避免把解析错误带到 STM32 上调试。"""

    def test_crc16_known_vector(self):
        # CRC-16/CCITT-FALSE 的标准校验字符串，期望结果是公开固定值 0x29B1。
        self.assertEqual(protocol.crc16_ccitt_false(b"123456789"), 0x29B1)

    def test_info_response_round_trip(self):
        info = protocol.FirmwareInfo(
            protocol_version=1,
            target_id=0x8A122940,
            firmware_version=7,
            total_size=40824,
            payload_crc32=0x542BA2C3,
            chunk_size=256,
        )

        encoded = protocol.build_info_response(info)
        self.assertEqual(protocol.parse_info_response(encoded), info)

    def test_no_image_info_response(self):
        self.assertIsNone(protocol.parse_info_response(b"+STMOTAINFO:0\r\nOK\r\n"))

    def test_upload_commands(self):
        payload = b"123456789"
        self.assertEqual(protocol.build_begin_command(264), b"AT+STMOTABEGIN=264\r\n")
        self.assertEqual(
            protocol.build_write_command(256, payload),
            b"AT+STMOTAWRITE=256,9,0x29B1\r\n",
        )

    def test_rejects_upload_block_outside_cache(self):
        with self.assertRaisesRegex(protocol.ProtocolError, "缓存范围"):
            protocol.build_write_command(protocol.MAX_IMAGE_SIZE - 1, b"12")

    def test_commit_response(self):
        self.assertEqual(
            protocol.parse_commit_response(
                b"+STMOTACOMMIT:10,40824,542BA2C3\r\nOK\r\n"
            ),
            (10, 40824, 0x542BA2C3),
        )

    def test_read_command_round_trip(self):
        command = protocol.build_read_command(request_id=9, offset=1024, length=256)
        self.assertEqual(
            protocol.parse_read_command(command),
            protocol.ReadRequest(request_id=9, offset=1024, length=256),
        )

    def test_rejects_read_outside_image(self):
        request = protocol.ReadRequest(request_id=1, offset=40700, length=200)
        with self.assertRaisesRegex(protocol.ProtocolError, "固件范围"):
            protocol.validate_read_range(request, total_size=40824)

    def test_rejects_chunk_larger_than_limit(self):
        with self.assertRaisesRegex(protocol.ProtocolError, "块长度"):
            protocol.build_read_command(request_id=1, offset=0, length=257)

    def test_binary_response_does_not_search_for_text_inside_payload(self):
        # payload 故意包含 NUL、CRLF 和字符串 OK；解析器只能相信头部 length。
        payload = b"\x00begin\r\nOK\r\nend\xff"
        encoded = protocol.build_data_response(
            request_id=3,
            offset=2048,
            payload=payload,
        )
        parsed = protocol.parse_data_response(encoded)

        self.assertEqual(parsed.request_id, 3)
        self.assertEqual(parsed.offset, 2048)
        self.assertEqual(parsed.payload, payload)

    def test_rejects_truncated_binary_response(self):
        encoded = protocol.build_data_response(3, 2048, b"payload")
        with self.assertRaisesRegex(protocol.ProtocolError, "截断|长度"):
            protocol.parse_data_response(encoded[:-1])

    def test_rejects_bad_block_crc(self):
        encoded = bytearray(protocol.build_data_response(3, 2048, b"payload"))
        header_end = encoded.index(b"\r\n") + 2
        encoded[header_end] ^= 0x01
        with self.assertRaisesRegex(protocol.ProtocolError, "CRC16"):
            protocol.parse_data_response(bytes(encoded))

    def test_rejects_mismatched_expected_offset(self):
        encoded = protocol.build_data_response(3, 2048, b"payload")
        with self.assertRaisesRegex(protocol.ProtocolError, "offset"):
            protocol.parse_data_response(
                encoded,
                expected_request_id=3,
                expected_offset=1024,
            )


if __name__ == "__main__":
    unittest.main()
