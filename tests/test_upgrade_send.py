import importlib.util
import tempfile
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


class ScriptedSerial:
    def __init__(self, responses):
        self.responses = list(responses)
        self.pending = bytearray()
        self.write_count = 0

    def reset_input_buffer(self):
        self.pending.clear()

    def write(self, _data):
        self.write_count += 1
        if self.responses:
            self.pending.extend(self.responses.pop(0))

    def read(self, size):
        result = bytes(self.pending[:size])
        del self.pending[:size]
        return result


class UpgradeSendImageTests(unittest.TestCase):
    def test_builds_package_from_raw_payload(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "app_payload.bin"
            path.write_bytes(b"raw app payload")
            image, info = sender.load_firmware_image(path, version=12)

        self.assertEqual(image, packer.build_package(b"raw app payload", version=12))
        self.assertEqual(info["version"], 12)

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

    def test_start_low_version_stops_without_retry(self):
        serial = ScriptedSerial(
            [bytes([sender.NACK]) + (7).to_bytes(4, "little")]
        )

        result = sender.send_start_with_retry(serial, b"start", download_version=6)

        self.assertEqual(result, sender.START_VERSION_TOO_LOW)
        self.assertEqual(serial.write_count, 1)

    def test_start_higher_version_generic_nack_can_retry(self):
        serial = ScriptedSerial(
            [bytes([sender.NACK]) + (7).to_bytes(4, "little"), bytes([sender.ACK])]
        )

        result = sender.send_start_with_retry(serial, b"start", download_version=8)

        self.assertEqual(result, sender.START_OK)
        self.assertEqual(serial.write_count, 2)

    def test_start_invalid_current_version_can_retry(self):
        serial = ScriptedSerial(
            [
                bytes([sender.NACK])
                + sender.VERSION_UNAVAILABLE.to_bytes(4, "little"),
                bytes([sender.ACK]),
            ]
        )

        result = sender.send_start_with_retry(serial, b"start", download_version=8)

        self.assertEqual(result, sender.START_OK)


if __name__ == "__main__":
    unittest.main()
