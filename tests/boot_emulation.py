"""共用 Cortex-M3 编译和仿真工具，不包含 C3 或 IAP 的业务策略。"""
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile
import unittest

try:
    import unicorn
    from unicorn import arm_const
except ImportError:
    unicorn = None

ROOT = Path(__file__).resolve().parents[1]


def production_function(source, name):
    match = re.search(r"^(?:static )?(?:uint(?:8|16|32)_t|void|int) " + name + r"\([^)]*\)\s*\{.*?^\}",
                      source, re.MULTILINE | re.DOTALL)
    if match is None:
        raise AssertionError("Production function not found: " + name)
    return match.group(0)


class BootEmulationTestCase(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        compiler = os.environ.get("KEIL_ARMCLANG")
        linker = os.environ.get("KEIL_ARMLINK")
        if unicorn is None or not compiler or not linker:
            raise unittest.SkipTest("requires unicorn, KEIL_ARMCLANG and KEIL_ARMLINK")
        cls.temp = tempfile.TemporaryDirectory(prefix="boot-emulation-")
        cls.addClassCleanup(cls.temp.cleanup)
        directory = Path(cls.temp.name)
        source = (ROOT / "User/main.c").read_text("utf-8")
        names = cls.function_names
        sources = {"User/main.c": source}
        functions = []
        for name in names:
            path = getattr(cls, "function_sources", {}).get(name, "User/main.c")
            if path not in sources:
                sources[path] = (ROOT / path).read_text("utf-8")
            functions.append(production_function(sources[path], name))
        functions = "\n\n".join(functions)
        globals_source = (ROOT / getattr(cls, "globals_source", "User/main.c")).read_text("utf-8")
        declarations = []
        for name in getattr(cls, "global_names", ()):
            match = re.search(r"^static uint(?:8|16|32)_t\s+" + name + r"\s*=.*?;",
                              globals_source, re.MULTILINE)
            if match is None:
                raise AssertionError("Production global not found: " + name)
            declarations.append(match.group(0))
        harness = (ROOT / "tests" / cls.harness_file).read_text("utf-8")
        target = directory / "test.c"
        harness = harness.replace("/* PRODUCTION_GLOBALS */", "\n".join(declarations))
        target.write_bytes(harness.replace("/* PRODUCTION_FUNCTIONS */", functions).encode("utf-8"))
        obj = directory / "test.o"
        elf = directory / "test.axf"
        subprocess.run([compiler, "--target=arm-arm-none-eabi", "-mcpu=cortex-m3",
                        "-mthumb", "-DSTM32F10X_MD", "-O1", "-fno-builtin", "-c", str(target), "-o", str(obj)]
                       + ["-I" + str(ROOT / name) for name in ("User", "Hardware", "Start", "Library")],
                       check=True)
        subprocess.run([linker, "--entry=test_entry", "--ro_base=0x08000000",
                        "--rw_base=0x20000000", str(obj), "-o", str(elf)],
                       check=True)
        cls.elf = elf.read_bytes()

    def execute(self, scenario):
        machine = unicorn.Uc(unicorn.UC_ARCH_ARM, unicorn.UC_MODE_THUMB | unicorn.UC_MODE_MCLASS)
        machine.mem_map(0x08000000, 0x10000)
        machine.mem_map(0x20000000, 0x5000)
        machine.mem_map(0x1000, 0x1000)
        entry, offset = struct.unpack_from("<II", self.elf, 24)
        size, count = struct.unpack_from("<HH", self.elf, 42)
        for index in range(count):
            kind, file_offset, address, _, file_size, _, _, _ = struct.unpack_from(
                "<IIIIIIII", self.elf, offset + index * size)
            if kind == 1 and file_size:
                machine.mem_write(address, self.elf[file_offset:file_offset + file_size])
        machine.reg_write(arm_const.UC_ARM_REG_SP, 0x20005000)
        machine.reg_write(arm_const.UC_ARM_REG_LR, 0x1001)
        machine.reg_write(arm_const.UC_ARM_REG_R0, scenario)
        machine.emu_start(entry | 1, 0x1000, count=getattr(self, "instruction_limit", 100000))
        self.assertEqual(machine.reg_read(arm_const.UC_ARM_REG_PC), 0x1000,
                         "control flow did not return")
        return machine.reg_read(arm_const.UC_ARM_REG_R0)
