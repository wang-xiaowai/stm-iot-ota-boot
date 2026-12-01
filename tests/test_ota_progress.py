"""编译完整进度模块，在 Cortex-M3 中模拟 NOR Flash 和半字写入断电。"""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

import boot_emulation


class OtaProgressTests(boot_emulation.BootEmulationTestCase):
    instruction_limit = 30000000

    @classmethod
    def setUpClass(cls):
        compiler = os.environ.get("KEIL_ARMCLANG")
        linker = os.environ.get("KEIL_ARMLINK")
        if boot_emulation.unicorn is None or not compiler or not linker:
            raise unittest.SkipTest("requires unicorn, KEIL_ARMCLANG and KEIL_ARMLINK")
        cls.temp = tempfile.TemporaryDirectory(prefix="ota-progress-")
        cls.addClassCleanup(cls.temp.cleanup)
        directory = Path(cls.temp.name)
        objects = []
        for name in ("User/ota_progress.c", "tests/ota_progress_harness.c"):
            obj = directory / (Path(name).stem + ".o")
            subprocess.run([compiler, "--target=arm-arm-none-eabi", "-mcpu=cortex-m3",
                            "-mthumb", "-O1", "-fno-builtin", "-Wall", "-Wextra", "-Werror",
                            "-I" + str(boot_emulation.ROOT / "User"), "-c",
                            str(boot_emulation.ROOT / name), "-o", str(obj)], check=True)
            objects.append(str(obj))
        elf = directory / "test.axf"
        subprocess.run([linker, "--entry=test_entry", "--ro_base=0x08000000",
                        "--rw_base=0x20000000", *objects, "-o", str(elf)], check=True)
        cls.elf = elf.read_bytes()

    def test_layout_crc_and_page_order(self):
        for scenario in (0, 1, 2, 3, 4, 14, 15, 22):
            with self.subTest(scenario=scenario):
                self.assertEqual(self.execute(scenario), 0, "返回值为 C 测试失败的行号")

    def test_validation_and_failures(self):
        for scenario in (5, 6, 7, 8, 9, 10, 11, 12, 13, 16, 17, 18, 19, 20, 21):
            with self.subTest(scenario=scenario):
                self.assertEqual(self.execute(scenario), 0, "返回值为 C 测试失败的行号")

    def test_torn_header_at_every_halfword(self):
        for scenario in range(100, 132):
            with self.subTest(scenario=scenario):
                self.assertEqual(self.execute(scenario), 0, "返回值为 C 测试失败的行号")

    def test_torn_page_record_at_every_halfword(self):
        for scenario in range(200, 216):
            with self.subTest(scenario=scenario):
                self.assertEqual(self.execute(scenario), 0, "返回值为 C 测试失败的行号")

    def test_torn_valid_record_at_every_halfword(self):
        for scenario in range(300, 316):
            with self.subTest(scenario=scenario):
                self.assertEqual(self.execute(scenario), 0, "返回值为 C 测试失败的行号")
