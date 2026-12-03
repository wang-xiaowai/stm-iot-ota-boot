"""执行实际传输模块，用虚拟串口时序验证 BUSY 和总预算。"""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

import boot_emulation


class BootTransportBusyTests(boot_emulation.BootEmulationTestCase):
    instruction_limit = 30000000

    @classmethod
    def setUpClass(cls):
        compiler = os.environ.get('KEIL_ARMCLANG')
        linker = os.environ.get('KEIL_ARMLINK')
        if boot_emulation.unicorn is None or not compiler or not linker:
            raise unittest.SkipTest('requires unicorn, KEIL_ARMCLANG and KEIL_ARMLINK')
        cls.temp = tempfile.TemporaryDirectory(prefix='boot-transport-busy-')
        cls.addClassCleanup(cls.temp.cleanup)
        directory = Path(cls.temp.name)
        objects = []
        for name in ('User/ota_transport.c', 'tests/boot_transport_busy_harness.c'):
            obj = directory / (Path(name).stem + '.o')
            subprocess.run([compiler, '--target=arm-arm-none-eabi', '-mcpu=cortex-m3',
                            '-mthumb', '-O1', '-fno-builtin', '-DSTM32F10X_MD',
                            '-DUSE_STDPERIPH_DRIVER', '-c', str(boot_emulation.ROOT / name), '-o', str(obj)]
                           + ['-I' + str(boot_emulation.ROOT / folder)
                              for folder in ('User', 'Hardware', 'Start', 'Library')], check=True)
            objects.append(str(obj))
        elf = directory / 'test.axf'
        subprocess.run([linker, '--entry=test_entry', '--ro_base=0x08000000',
                        '--rw_base=0x20000000', *objects, '-o', str(elf)], check=True)
        cls.elf = elf.read_bytes()

    def test_busy_handoff_and_deadline(self):
        names = ('BUSY 后旧联网命令7秒结束再查询', '一直忙20秒退出', '旧OK不能作为INFO',
                 '不断BUSY也不能突破总预算', 'INFO缺少OK不成功', '持续噪声不能无限排空', '普通INFO',
                 '单次查询不继承旧握手时限', '第二轮握手重新计时', '截止前剩余时间不足以收完整响应')
        for scenario, name in enumerate(names):
            with self.subTest(name=name):
                self.assertEqual(self.execute(scenario), 0, '返回值为 C 断言行号')
