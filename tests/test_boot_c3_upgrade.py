"""完整 C3 和进度模块联动：续传、整页重试、身份约束及 IAP 迁移。"""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

import boot_emulation


class BootC3UpgradeTests(boot_emulation.BootEmulationTestCase):
    instruction_limit = 30000000

    @classmethod
    def setUpClass(cls):
        compiler = os.environ.get("KEIL_ARMCLANG")
        linker = os.environ.get("KEIL_ARMLINK")
        if boot_emulation.unicorn is None or not compiler or not linker:
            raise unittest.SkipTest("requires unicorn, KEIL_ARMCLANG and KEIL_ARMLINK")
        cls.temp = tempfile.TemporaryDirectory(prefix="boot-c3-progress-")
        cls.addClassCleanup(cls.temp.cleanup)
        directory = Path(cls.temp.name)
        objects = []
        for name in ("User/ota_progress.c", "User/c3_upgrade.c", "User/boot_ota_log.c",
                     "tests/boot_c3_upgrade_harness.c"):
            obj = directory / (Path(name).stem + ".o")
            subprocess.run([compiler, "--target=arm-arm-none-eabi", "-mcpu=cortex-m3",
                            "-mthumb", "-O1", "-fno-builtin", "-DSTM32F10X_MD", "-DUSE_STDPERIPH_DRIVER", "-c",
                            str(boot_emulation.ROOT / name), "-o", str(obj)]
                           + ["-I" + str(boot_emulation.ROOT / folder)
                              for folder in ("User", "Hardware", "Start", "Library")], check=True)
            objects.append(str(obj))
        elf = directory / "test.axf"
        subprocess.run([linker, "--entry=test_entry", "--ro_base=0x08000000",
                        "--rw_base=0x20000000", *objects, "-o", str(elf)], check=True)
        cls.elf = elf.read_bytes()

    def test_c3_cache_and_recovery_paths(self):
        cases = ["首次下载并提交 VALID", "中断后跳过已完成页", "缓存身份不同拒绝",
                 "无缓存不擦写", "已完成页损坏重来", "未完成页整页重写",
                 "旧 IAP 与 C3 事务迁移", "VERIFYING 直接校验", "VALID 仍要求缓存",
                 "槽耗尽显式重建", "错误 INFO 不擦写", "旧 VALID 无缓存也拒绝",
                 "正常 App 拒绝同版本", "正常 App 拒绝降级", "旧 VALID 同缓存快速确认",
                 "损坏进度记录不擦写"]
        for scenario, name in enumerate(cases):
            with self.subTest(name=name):
                self.assertEqual(self.execute(scenario), 0, "返回值为 C 断言失败的行号")

    def test_log_output_and_timeout(self):
        for scenario in (16, 17, 18):
            with self.subTest(scenario=scenario):
                self.assertEqual(self.execute(scenario), 0, "返回值为 C 断言失败的行号")
