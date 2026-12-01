"""C3 只拉取和验证 ESP 固件，不清请求、不启动 App、不调用 IAP。"""
import boot_emulation


class BootC3UpgradeTests(boot_emulation.BootEmulationTestCase):
    function_names = ("ota_transaction_is_unfinished", "c3_upgrade_run")
    function_sources = {"ota_transaction_is_unfinished": "User/ota_transaction.c",
                        "c3_upgrade_run": "User/c3_upgrade.c"}
    harness_file = "boot_c3_upgrade_harness.c"

    def test_c3_cache_and_recovery_paths(self):
        # 返回值依次记录结果、清请求次数、跳 App 次数和事务建立次数。
        cases = [
            ("same cached image confirmed", 0, 1),
            ("no cache returns failure", 1, 0),
            ("transport failure returns failure", 2, 0),
            ("newer cache starts upgrade", 3, 0x01000000),
            ("same version without transaction rejected", 4, 0),
            ("transaction version mismatch", 5, 0),
            ("no cache even with historical VALID length", 6, 0),
            ("no cache even with historical VALID CRC", 7, 0),
            ("damaged App without cache", 8, 0),
            ("WRITING without cache", 9, 0),
            ("VERIFYING without cache", 10, 0),
            ("C3 never clears request", 11, 1),
            ("older cache rejected", 12, 0),
            ("WRITING still downloads", 13, 0),
            ("VERIFYING commits without clearing or jumping", 14, 1),
            ("first upgrade starts", 15, 0x01000000),
            ("no cache with historical VALID version", 16, 0),
            ("new image reaches VALID", 17, 0x01000001),
            ("download failure stays in Boot", 18, 0x01000000),
            ("VERIFYING commit failure", 19, 0x01000000),
            ("VALID commit failure", 20, 0x01000000),
            ("downloaded image verification fails", 21, 0x01000000),
            ("legacy IAP VALID cannot bypass missing ESP cache", 22, 0),
            ("legacy IAP VALID does not masquerade as C3 completion", 23, 0),
            ("invalid App can be rescued from ESP", 24, 0x01000001),
            ("WRITING resumes from matching cache", 25, 1),
            ("VERIFYING damaged image downloads again", 26, 0x01000001),
        ]
        for name, scenario, expected in cases:
            with self.subTest(name=name):
                self.assertEqual(self.execute(scenario), expected)
