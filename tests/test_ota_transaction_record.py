import unittest

from tools import ota_transaction_record as transaction


class OtaTransactionRecordTests(unittest.TestCase):
    def test_rejects_image_too_short_to_hold_vector_table(self):
        # 包头后至少还要有 8 字节，分别存放 App 的初始栈顶和复位入口。
        too_short = transaction.TransactionInfo(
            transaction.State.WRITING,
            0,
            4,
            transaction.MIN_TOTAL_SIZE - 1,
            0x12345678,
        )
        with self.assertRaises(ValueError):
            transaction.encode_record(too_short)

    def test_record_round_trip(self):
        info = transaction.TransactionInfo(
            state=transaction.State.WRITING,
            sequence=3,
            firmware_version=12,
            total_size=40824,
            payload_crc32=0x542BA2C3,
        )
        encoded = transaction.encode_record(info)
        self.assertEqual(len(encoded), transaction.RECORD_SIZE)
        self.assertEqual(transaction.decode_record(encoded), info)

    def test_torn_first_record_is_not_accepted(self):
        page = bytearray(b"\xFF" * transaction.PAGE_SIZE)
        record = transaction.encode_record(
            transaction.TransactionInfo(transaction.State.WRITING, 0, 4, 40824, 0x12345678)
        )

        # commit 是最后两个半字。少写任意一个半字，都不能把记录误判为已提交。
        for written_halfwords in range(transaction.RECORD_SIZE // 2):
            torn_page = bytearray(page)
            transaction.program_record_prefix(torn_page, 0, record, written_halfwords)
            self.assertIsNone(transaction.scan_latest(torn_page))

    def test_old_writing_survives_torn_newer_state(self):
        writing = transaction.TransactionInfo(
            transaction.State.WRITING, 0, 4, 40824, 0x12345678
        )
        verifying = writing._replace(state=transaction.State.VERIFYING, sequence=1)
        page = bytearray(b"\xFF" * transaction.PAGE_SIZE)
        transaction.program_record_prefix(
            page,
            0,
            transaction.encode_record(writing),
            transaction.RECORD_SIZE // 2,
        )

        for written_halfwords in range(transaction.RECORD_SIZE // 2):
            torn_page = bytearray(page)
            transaction.program_record_prefix(
                torn_page,
                1,
                transaction.encode_record(verifying),
                written_halfwords,
            )
            self.assertEqual(transaction.scan_latest(torn_page), writing)

    def test_new_committed_state_becomes_latest(self):
        writing = transaction.TransactionInfo(
            transaction.State.WRITING, 0, 4, 40824, 0x12345678
        )
        verifying = writing._replace(state=transaction.State.VERIFYING, sequence=1)
        page = bytearray(b"\xFF" * transaction.PAGE_SIZE)
        transaction.program_record_prefix(page, 0, transaction.encode_record(writing), 16)
        transaction.program_record_prefix(page, 1, transaction.encode_record(verifying), 16)
        self.assertEqual(transaction.scan_latest(page), verifying)

    def test_crc_corruption_is_rejected_even_with_commit(self):
        record = bytearray(
            transaction.encode_record(
                transaction.TransactionInfo(
                    transaction.State.WRITING, 0, 4, 40824, 0x12345678
                )
            )
        )
        record[transaction.FIRMWARE_VERSION_OFFSET] ^= 0x01
        self.assertIsNone(transaction.decode_record(bytes(record)))

    def test_torn_slot_is_skipped_when_finding_next_erased_slot(self):
        page = bytearray(b"\xFF" * transaction.PAGE_SIZE)
        record = transaction.encode_record(
            transaction.TransactionInfo(transaction.State.WRITING, 0, 4, 40824, 0x12345678)
        )
        transaction.program_record_prefix(page, 0, record, 3)
        self.assertEqual(transaction.find_first_erased_slot(page), 1)


if __name__ == "__main__":
    unittest.main()
