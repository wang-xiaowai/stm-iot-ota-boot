"""执行实际救援 DATA/START/END 控制流，检查丢 ACK 后重发及错误帧处理。"""
import boot_emulation


class BootRescueDataTests(boot_emulation.BootEmulationTestCase):
    function_names = ("ota_transaction_is_unfinished", "process_rescue_data", "process_rescue_end", "iap_upgrade_process_frame")
    function_sources = {name: "User/iap_upgrade.c" for name in function_names}
    function_sources["ota_transaction_is_unfinished"] = "User/ota_transaction.c"
    globals_source = "User/iap_upgrade.c"
    global_names = ("total_len", "write_add", "expected_seq", "last_written_block_length")
    harness_file = "boot_rescue_data_harness.c"

    def test_lost_ack_and_invalid_retransmissions(self):
        # 返回值依次记录 ACK、NACK、写 Flash 调用次数及状态错误标记。
        cases = [
            ("短尾块重发", 0, 3, 0, 2),
            ("满长尾块重发", 1, 3, 0, 2),
            ("剩余空间小于重发长度", 2, 2, 0, 1),
            ("同序号但内容不同", 3, 2, 1, 2),
            ("同序号但长度不同", 4, 2, 1, 2),
            ("更早的旧块", 5, 2, 1, 2),
            ("超前序号", 6, 1, 1, 1),
            ("尚未开始升级", 7, 0, 1, 0),
            ("空数据块", 8, 0, 1, 0),
            ("超过接收缓冲区", 9, 0, 1, 0),
            ("写失败后重试", 10, 1, 1, 2),
            ("序号回绕", 11, 3, 0, 2),
            ("新 START 清除重发历史", 12, 3, 0, 2),
            ("写满后追加新数据", 13, 2, 1, 2),
            ("多次补回 ACK", 14, 5, 0, 2),
            ("补 ACK 后正常 END", 15, 4, 0, 2),
            ("奇数长度尾块", 16, 3, 0, 2),
            ("首块前伪装旧序号", 17, 0, 1, 0),
            ("Flash 内容不一致", 18, 1, 1, 1),
        ]
        for name, scenario, ack, nack, writes in cases:
            with self.subTest(name=name):
                self.assertEqual(self.execute(scenario), ack | (nack<<8) | (writes<<16))

    def test_start_updates_session_only_after_acceptance(self):
        cases = [
            ("START 帧长错误", 19, 1, 1, 1),
            ("START 包长过小", 20, 1, 1, 1),
            ("START 包长过大", 21, 1, 1, 1),
            ("START 同版本", 22, 1, 1, 1),
            ("START 低版本", 23, 1, 1, 1),
            ("START 事务建立失败", 24, 1, 1, 1),
            ("START 成功后统一提交会话", 25, 3, 0, 2),
            ("拒绝 START 后继续旧会话", 26, 3, 1, 2),
            ("C3 未完成时 IAP 同版本可接管", 27, 3, 0, 2),
        ]
        for name, scenario, ack, nack, writes in cases:
            with self.subTest(name=name):
                self.assertEqual(self.execute(scenario), ack | (nack<<8) | (writes<<16))
