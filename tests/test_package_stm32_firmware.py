import importlib.util
import struct
import unittest
from pathlib import Path


MODULE_PATH = (
    Path(__file__).resolve().parents[1] / "tools" / "package_stm32_firmware.py"
)
SPEC = importlib.util.spec_from_file_location("package_stm32_firmware", MODULE_PATH)
packer = importlib.util.module_from_spec(SPEC)
assert SPEC.loader is not None
SPEC.loader.exec_module(packer)


class PackageFirmwareTests(unittest.TestCase):
    def test_builds_and_parses_valid_package(self):
        payload = bytes(range(256)) * 3
        image = packer.build_package(payload, version=7)
        info = packer.parse_and_validate_package(image)

        self.assertEqual(len(image), packer.HEADER_SIZE + len(payload))
        self.assertEqual(image[packer.HEADER_SIZE :], payload)
        self.assertEqual(info["version"], 7)
        self.assertEqual(info["payload_size"], len(payload))
        self.assertEqual(info["target_id"], 0x8A122940)
        self.assertEqual(
            struct.unpack_from("<I", image, packer.PAYLOAD_CRC32_OFFSET)[0],
            packer.crc32_iso_hdlc(payload),
        )

    def test_rejects_empty_payload(self):
        with self.assertRaisesRegex(packer.ImageFormatError, "不能为空"):
            packer.build_package(b"", version=1)

    def test_rejects_payload_larger_than_app_capacity(self):
        payload = b"\x00" * (packer.MAX_PAYLOAD_SIZE + 1)
        with self.assertRaisesRegex(packer.ImageFormatError, "超过上限"):
            packer.build_package(payload, version=1)

    def test_detects_payload_corruption(self):
        image = bytearray(packer.build_package(b"payload", version=2))
        image[-1] ^= 0x01
        with self.assertRaisesRegex(packer.ImageFormatError, "payload CRC32"):
            packer.parse_and_validate_package(bytes(image))

    def test_detects_header_corruption(self):
        image = bytearray(packer.build_package(b"payload", version=2))
        image[24] ^= 0x01
        with self.assertRaisesRegex(packer.ImageFormatError, "固件头 CRC32"):
            packer.parse_and_validate_package(bytes(image))


if __name__ == "__main__":
    unittest.main()
