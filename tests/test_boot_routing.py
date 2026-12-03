"""检查主流程实际进入 IAP 或 App，C3 失败不能清请求或启动旧 App。"""
import boot_emulation


class BootRoutingTests(boot_emulation.BootEmulationTestCase):
    function_names = ("ota_transaction_is_unfinished", "boot_has_unfinished_upgrade", "boot_prepare_app", "main")
    function_sources = {"ota_transaction_is_unfinished": "User/ota_transaction.c"}
    harness_file = "boot_routing_harness.c"

    def test_c3_failure_hands_control_to_iap(self):
        cases = [
            ("有请求和历史 VALID，C3 失败", 0, 0x10101),
            ("有请求但无事务，C3 失败", 1, 0x10101),
            ("正常启动完整 App", 2, 0x11000),
            ("无请求但 App 损坏", 3, 0x10100),
            ("WRITING 即使请求丢失也尝试恢复", 4, 0x10101),
            ("VERIFYING 即使请求丢失也尝试恢复", 5, 0x10101),
            ("C3 成功才清请求并启动", 6, 0x11011),
            ("清请求失败仍进 IAP", 7, 0x10111),
            ("无请求的 VALID 不触发 C3", 8, 0x11000),
            ("无请求的 VALID 不能启动损坏 App", 9, 0x10100),
            ("有请求且 App 损坏仍可进入 IAP", 10, 0x10101),
            ("未完成事务恢复成功才启动", 11, 0x11011),
            ("新进度 WRITING 自动恢复", 12, 0x10101),
            ("新进度 VERIFYING 自动恢复", 13, 0x10101),
            ("新进度 VALID 正常启动", 14, 0x11000),
            ("新进度损坏留在救援", 15, 0x10101),
            ("未提交页头不能当成空页", 16, 0x10101),
        ]
        for name, scenario, expected in cases:
            with self.subTest(name=name):
                self.assertEqual(self.execute(scenario), expected)
