import unittest

from tools import package_stm32_firmware as packer
from tools import stmota_protocol as protocol
from tools.stmota_mock_c3 import MockC3Cache


class MockC3CacheTests(unittest.TestCase):
    def setUp(self):
        # 使用包含多种字节的小固件，确保模拟端返回的是原始包，而不是文本编码结果。
        self.image = packer.build_package(bytes(range(256)) * 4, version=12)

    def test_info_comes_from_validated_package_header(self):
        mock = MockC3Cache(self.image)
        response = mock.handle_command(protocol.INFO_COMMAND)
        info = protocol.parse_info_response(response)

        self.assertEqual(info.firmware_version, 12)
        self.assertEqual(info.total_size, len(self.image))
        self.assertEqual(info.payload_crc32, packer.crc32_iso_hdlc(self.image[256:]))

    def test_read_returns_requested_range(self):
        mock = MockC3Cache(self.image)
        command = protocol.build_read_command(5, offset=256, length=128)
        response = mock.handle_command(command)
        parsed = protocol.parse_data_response(
            response,
            expected_request_id=5,
            expected_offset=256,
        )
        self.assertEqual(parsed.payload, self.image[256:384])

    def test_repeated_request_is_idempotent(self):
        mock = MockC3Cache(self.image)
        command = protocol.build_read_command(7, offset=512, length=64)
        self.assertEqual(mock.handle_command(command), mock.handle_command(command))

    def test_drop_once_only_drops_first_matching_response(self):
        mock = MockC3Cache(self.image, drop_once_offset=512)
        command = protocol.build_read_command(1, offset=512, length=64)

        self.assertIsNone(mock.handle_command(command))
        self.assertIsNotNone(mock.handle_command(command))

    def test_corrupt_crc_once_then_returns_good_response(self):
        mock = MockC3Cache(self.image, corrupt_crc_once_offset=512)
        command = protocol.build_read_command(1, offset=512, length=64)

        with self.assertRaisesRegex(protocol.ProtocolError, "CRC16"):
            protocol.parse_data_response(mock.handle_command(command))
        protocol.parse_data_response(mock.handle_command(command))

    def test_out_of_range_read_returns_error(self):
        mock = MockC3Cache(self.image)
        command = protocol.build_read_command(1, offset=len(self.image) - 10, length=20)
        self.assertEqual(mock.handle_command(command), b"ERROR\r\n")


if __name__ == "__main__":
    unittest.main()

