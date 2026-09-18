import importlib.util
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location("stmota_upload", ROOT / "stmota_upload.py")
uploader = importlib.util.module_from_spec(SPEC)
assert SPEC.loader is not None
SPEC.loader.exec_module(uploader)


class ScriptedSerial:
    def __init__(self, responses):
        self.responses = list(responses)
        self.pending = bytearray()
        self.writes = []

    def reset_input_buffer(self):
        self.pending.clear()

    def write(self, data):
        self.writes.append(bytes(data))
        if self.responses:
            self.pending.extend(self.responses.pop(0))

    def flush(self):
        pass

    def read(self, size):
        result = bytes(self.pending[:size])
        del self.pending[:size]
        return result


class StmotaUploadTests(unittest.TestCase):
    def test_loads_prepackaged_image_without_wrapping_again(self):
        image = uploader.upgrade_send.build_package(b"valid payload", version=14)
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "stm32-v14.bin"
            path.write_bytes(image)
            loaded, info, source = uploader.load_input_image(None, str(path))

        self.assertEqual(loaded, image)
        self.assertEqual(info["version"], 14)
        self.assertIn("完整 OTA 包", source)

    def test_raw_payload_still_uses_requested_version(self):
        payload = b"raw app payload"
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "app_payload.bin"
            path.write_bytes(payload)
            image, info, source = uploader.load_input_image(str(path), None, version=15)

        self.assertEqual(
            image,
            uploader.upgrade_send.build_package(payload, version=15),
        )
        self.assertEqual(info["version"], 15)
        self.assertIn("App payload", source)

    def test_text_command_ignores_echo_and_busy(self):
        ser = ScriptedSerial(
            [b"AT+STMOTAINFO?\r\r\nbusy p...\r\n+STMOTAINFO:0\r\n\r\nOK\r\n"]
        )
        lines, terminal = uploader.AtTransport(ser).command(
            uploader.protocol.INFO_COMMAND, timeout=0.2
        )
        self.assertEqual(terminal, b"OK")
        self.assertEqual(lines, [b"+STMOTAINFO:0\r\n"])

    def test_write_block_waits_for_prompt_then_payload(self):
        payload = b"123456789"
        ser = ScriptedSerial([b"OK\r\n>", b"\r\nSEND OK\r\n"])
        result = uploader.AtTransport(ser).write_block(0, payload)
        self.assertTrue(result)
        self.assertEqual(ser.writes[1], payload)

    def test_read_block_preserves_binary_newlines_and_ok(self):
        payload = b"\x00begin\r\nOK\r\nend\xff"
        response = uploader.protocol.build_data_response(3, 20, payload)
        ser = ScriptedSerial([b"busy p...\r\n" + response])
        result = uploader.AtTransport(ser).read_block(3, 20, len(payload))
        self.assertEqual(result, payload)

    def test_single_response_rejects_duplicate_business_lines(self):
        with self.assertRaises(uploader.AtError):
            uploader._single_response(
                [b"+STMOTAINFO:0\r\n", b"+STMOTAINFO:0\r\n"],
                uploader.protocol.INFO_RESPONSE_PREFIX,
                b"OK",
            )


if __name__ == "__main__":
    unittest.main()
