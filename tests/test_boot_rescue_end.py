"""实际 END 控制流与真实镜像校验的 Cortex-M3 回归。"""
import boot_emulation


class BootRescueEndTests(boot_emulation.BootEmulationTestCase):
    function_names = ("flash_read_le16", "flash_read_le32", "flash_calc_crc",
                      "app_image_is_valid", "process_rescue_end")
    function_sources = {name: "User/boot_image.c" for name in function_names}
    function_sources["flash_calc_crc"] = "User/flash.c"
    function_sources["process_rescue_end"] = "User/iap_upgrade.c"
    globals_source = "User/iap_upgrade.c"
    global_names = ("total_len", "write_add")
    harness_file = "boot_rescue_end_harness.c"
    instruction_limit = 500000

    def check_cases(self, cases):
        for name, scenario, ack, nack, verifying, valid, clear, jumps in cases:
            with self.subTest(name=name):
                expected = ack | (nack<<4) | (verifying<<8) | (valid<<12) | (clear<<16) | (jumps<<20)
                self.assertEqual(self.execute(scenario), expected)

    def test_start_and_image_must_match(self):
        self.check_cases([
            ("合法镜像", 0, 1, 0, 1, 1, 1, 1),
            ("包头版本与 START 不同", 1, 0, 1, 0, 0, 0, 0),
            ("包头 payload 长度与 START 不同", 2, 0, 1, 0, 0, 0, 0),
            ("事务总长与当前会话不同", 3, 0, 1, 0, 0, 0, 0),
            ("END 帧长错误", 13, 0, 1, 0, 0, 0, 0),
            ("数据尚未写完", 14, 0, 1, 0, 0, 0, 0),
            ("没有有效事务", 15, 0, 1, 0, 0, 0, 0),
            ("未知事务状态", 16, 0, 1, 0, 0, 0, 0),
            ("VALID 也不能接受错误版本", 17, 0, 1, 0, 0, 0, 0),
            ("VALID 也不能绕过整包 CRC", 18, 0, 1, 0, 0, 0, 0),
            ("没有当前接收会话", 19, 0, 1, 0, 0, 0, 0),
        ])

    def test_end_retries_resume_from_committed_state(self):
        self.check_cases([
            ("整包 CRC 错误后重试", 4, 1, 1, 1, 1, 1, 1),
            ("已有 VERIFYING", 5, 1, 0, 0, 1, 1, 1),
            ("已有 VALID", 6, 1, 0, 0, 0, 1, 1),
            ("VALID 提交失败后重试", 7, 1, 1, 1, 2, 1, 1),
            ("清请求失败后重试", 8, 1, 1, 1, 1, 2, 1),
            ("VERIFYING 提交失败后重试", 9, 1, 1, 2, 1, 1, 1),
            ("重复 END 不重复追加状态", 10, 2, 0, 1, 1, 2, 2),
            ("包头损坏后修复再重试", 11, 1, 1, 1, 1, 1, 1),
            ("payload 损坏后修复再重试", 12, 1, 1, 1, 1, 1, 1),
        ])
