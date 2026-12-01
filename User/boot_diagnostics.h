#ifndef BOOT_DIAGNOSTICS_H_
#define BOOT_DIAGNOSTICS_H_

#include "stm32f10x.h"

/*
 * INFO-only 是一个临时、安全的真机诊断开关：
 *   0：普通 Boot，按正式流程决定跳 App 或升级；
 *   1：只向 Python/C3 查询一次 INFO，把结果留在全局变量中，然后原地停住。
 *
 * 诊断模式不会调用 ota_transaction_start()，也不会调用 flash_write_data()，
 * 所以它不会擦除事务页、请求页或 App 区。正式生成 Boot 时必须保持为 0。
 */
#define BOOT_INFO_ONLY_TEST 0U
#define BOOT_BLOCK_ONLY_TEST 0U
#define BOOT_TRANSACTION_ONLY_TEST 0U
#define BOOT_BLOCK_RETRY_TEST 0U
#define BOOT_FLAG_CLEAR_TEST 0U
#define BOOT_USART_BRIDGE_TEST 0U

/* 正式构建关闭断电停点；诊断构建可通过编译宏指定停点。 */
#define BOOT_OTA_FAILPOINT_NONE               0U
#define BOOT_OTA_FAILPOINT_WRITING_COMMITTED  1U
#define BOOT_OTA_FAILPOINT_MID_WRITE           2U
#define BOOT_OTA_FAILPOINT_VERIFYING_COMMITTED 3U

#ifndef BOOT_OTA_FAILPOINT
#define BOOT_OTA_FAILPOINT BOOT_OTA_FAILPOINT_NONE
#endif

#if BOOT_OTA_FAILPOINT > BOOT_OTA_FAILPOINT_VERIFYING_COMMITTED
#error "Invalid BOOT_OTA_FAILPOINT"
#endif

/* 六种诊断模式只能选一个，避免测试流程互相覆盖。 */
#if (BOOT_INFO_ONLY_TEST + BOOT_BLOCK_ONLY_TEST + BOOT_TRANSACTION_ONLY_TEST \
	+ BOOT_BLOCK_RETRY_TEST + BOOT_FLAG_CLEAR_TEST + BOOT_USART_BRIDGE_TEST) > 1U
#error "Only one Boot diagnostic mode may be enabled"
#endif

/* 仅用于测试构建，不参与正式升级通道选择。 */
void boot_diagnostics_run(void);
#if BOOT_OTA_FAILPOINT != BOOT_OTA_FAILPOINT_NONE
void ota_test_failpoint(uint32_t point);
#else
#define ota_test_failpoint(point) ((void)(point))
#endif

#endif
