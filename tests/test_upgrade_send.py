import importlib.util
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]

PACKER_SPEC = importlib.util.spec_from_file_location(
    "package_stm32_firmware", ROOT / "tools" / "package_stm32_firmware.py"
)
packer = importlib.util.module_from_spec(PACKER_SPEC)
assert PACKER_SPEC.loader is not None
PACKER_SPEC.loader.exec_module(packer)

SENDER_SPEC = importlib.util.spec_from_file_location("upgrade_send", ROOT / "upgrade_send.py")
sender = importlib.util.module_from_spec(SENDER_SPEC)
assert SENDER_SPEC.loader is not None
SENDER_SPEC.loader.exec_module(sender)


class UpgradeSendImageTests(unittest.TestCase):
    def test_accepts_valid_prepackaged_image(self):
        image = packer.build_package(b"valid payload", version=9)
        info = sender.parse_and_validate_package(image)
        self.assertEqual(info["version"], 9)

    def test_rejects_bad_magic(self):
        image = bytearray(packer.build_package(b"payload", version=9))
        image[0] ^= 0x01
        with self.assertRaisesRegex(sender.ImageFormatError, "magic"):
            sender.parse_and_validate_package(bytes(image))

    def test_rejects_truncated_image(self):
        image = packer.build_package(b"payload", version=9)[:-1]
        with self.assertRaisesRegex(sender.ImageFormatError, "文件长度"):
            sender.parse_and_validate_package(image)

    def test_rejects_bad_payload_crc(self):
        image = bytearray(packer.build_package(b"payload", version=9))
        image[-1] ^= 0x01
        with self.assertRaisesRegex(sender.ImageFormatError, "payload CRC32"):
            sender.parse_and_validate_package(bytes(image))

    def test_rejects_oversized_image(self):
        image = packer.build_package(b"payload", version=9) + b"\xFF"
        with self.assertRaisesRegex(sender.ImageFormatError, "文件长度"):
            sender.parse_and_validate_package(image)


if __name__ == "__main__":
    unittest.main()
