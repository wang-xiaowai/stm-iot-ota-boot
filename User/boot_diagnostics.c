#include "boot_diagnostics.h"
#include "flash.h"
#include "usart.h"
#include "ota_transaction.h"
#include "ota_transport.h"
#include "ota_transport_protocol.h"

#if BOOT_INFO_ONLY_TEST
/*
 * 这些变量特意声明为 volatile，防止编译器把它们优化掉。
 * 查询结束后可使用 J-Link 直接观察，不需要在协议串口中插入调试文字。
 */
volatile uint32_t g_info_test_done=0U;
volatile uint32_t g_info_test_result=0xFFFFFFFFUL;
volatile uint32_t g_info_test_version=0U;
volatile uint32_t g_info_test_total_size=0U;
volatile uint32_t g_info_test_payload_crc32=0U;
volatile uint32_t g_info_test_chunk_size=0U;
#endif

#if BOOT_BLOCK_ONLY_TEST
/*
 * 单块测试固定读取固件 offset=1024 的 256 字节，也就是正式升级最先处理的块。
 * 数据只放在这个 RAM 数组里，J-Link 随后会把它导出与电脑上的固件逐字节比较。
 */
volatile uint32_t g_block_test_done=0U;
volatile uint32_t g_block_test_info_result=0xFFFFFFFFUL;
volatile uint32_t g_block_test_read_result=0xFFFFFFFFUL;
volatile uint32_t g_block_test_request_id=0U;
volatile uint32_t g_block_test_offset=PAGE_SIZE;
volatile uint32_t g_block_test_length=STMOTA_DEFAULT_CHUNK_SIZE;
volatile uint8_t g_block_test_data[STMOTA_DEFAULT_CHUNK_SIZE];
#endif

#if BOOT_TRANSACTION_ONLY_TEST
/*
 * 事务页测试只操作 0x08003800~0x08003BFF，不会擦写 App。
 * g_transaction_test_continue 初始为 0：写完 WRITING 后停住，等待 J-Link 检查。
 * J-Link 把它改成 1 后，程序才清除事务页并报告清除结果。
 */
volatile uint32_t g_transaction_test_done=0U;
volatile uint32_t g_transaction_test_start_result=0U;
volatile uint32_t g_transaction_test_load_result=0U;
volatile uint32_t g_transaction_test_state=0U;
volatile uint32_t g_transaction_test_sequence=0xFFFFFFFFUL;
volatile uint32_t g_transaction_test_version=0U;
volatile uint32_t g_transaction_test_total_size=0U;
volatile uint32_t g_transaction_test_payload_crc32=0U;
volatile uint32_t g_transaction_test_continue=0U;
volatile uint32_t g_transaction_test_cleanup_done=0U;
volatile uint32_t g_transaction_test_clear_result=0U;
#endif

#if BOOT_BLOCK_RETRY_TEST
/*
 * CRC 重试测试仍然只把一个 256 字节块放进 RAM，不写 App。
 * first_result 保存第一次故意失败的原因，final_result 保存最终结果。
 */
volatile uint32_t g_block_retry_test_done=0U;
volatile uint32_t g_block_retry_test_info_result=0xFFFFFFFFUL;
volatile uint32_t g_block_retry_test_first_result=0xFFFFFFFFUL;
volatile uint32_t g_block_retry_test_final_result=0xFFFFFFFFUL;
volatile uint32_t g_block_retry_test_attempts=0U;
volatile uint32_t g_block_retry_test_request_id=0U;
volatile uint32_t g_block_retry_test_offset=PAGE_SIZE;
volatile uint32_t g_block_retry_test_length=STMOTA_DEFAULT_CHUNK_SIZE;
volatile uint8_t g_block_retry_test_data[STMOTA_DEFAULT_CHUNK_SIZE];
#endif

#if BOOT_FLAG_CLEAR_TEST
/*
 * 请求标志擦除诊断只使用 5 个 32 位 RAM 变量：
 * before/raw_status/result/after 分别记录擦除前、底层状态、布尔结果和擦除后数值；
 * done 最后才置 1，避免 J-Link 在函数尚未执行完时读到一半的新、一半的旧数据。
 */
volatile uint32_t g_flag_clear_test_done=0U;
volatile uint32_t g_flag_clear_test_before=0U;
volatile uint32_t g_flag_clear_test_raw_status=0xFFFFFFFFUL;
volatile uint32_t g_flag_clear_test_result=0U;
volatile uint32_t g_flag_clear_test_after=0U;
#endif

#if BOOT_USART_BRIDGE_TEST
/* 测试用透明桥接：PC COM4/USART1 与 ESP-AT/USART2 互转。 */
static void run_usart_bridge_test(void)
{
	usart_init(&c3_transport_usart);
	while(1)
	{
		if((update_usart.usart->SR & USART_FLAG_RXNE)!=0U)
		{
			while((c3_transport_usart.usart->SR & USART_FLAG_TXE)==0U)
			{
			}
			c3_transport_usart.usart->DR=(uint8_t)update_usart.usart->DR;
		}
		if((c3_transport_usart.usart->SR & USART_FLAG_RXNE)!=0U)
		{
			while((update_usart.usart->SR & USART_FLAG_TXE)==0U)
			{
			}
			update_usart.usart->DR=(uint8_t)c3_transport_usart.usart->DR;
		}
	}
}
#endif

#if BOOT_OTA_FAILPOINT != BOOT_OTA_FAILPOINT_NONE
volatile uint32_t g_ota_failpoint_marker=0U;

void ota_test_failpoint(uint32_t point)
{
	uint32_t marker;
	if(BOOT_OTA_FAILPOINT!=point)
		return;
	marker=0x46500000UL | point;
	g_ota_failpoint_marker=marker;
	while(g_ota_failpoint_marker==marker)
	{
		/* 等待 J-Link 观察后执行复位或断电。 */
	}
}
#endif

#if BOOT_INFO_ONLY_TEST
/*
 * 本函数的数据流只有一条：
 *   初始化 C3 串口 -> 查询一次 INFO -> 保存结果 -> 停在安全循环。
 *
 * 这里故意不做 3 次重试，目的是让第一次真机实验的数据流尽量简单：
 * Python 收到一条命令，STM32 收到一条响应，方便我们逐项核对。
 */
static void run_info_only_test(void)
{
	ota_transport_info_t info;
	ota_transport_result_t result=OTA_TRANSPORT_BAD_ARGUMENT;

	info.firmware_version=0U;
	info.total_size=0U;
	info.payload_crc32=0U;
	info.chunk_size=0U;
	if(ota_transport_begin(&c3_transport_usart))
		result=ota_transport_get_info(&c3_transport_usart,&info);

	g_info_test_result=(uint32_t)result;
	if(result==OTA_TRANSPORT_OK)
	{
		g_info_test_version=info.firmware_version;
		g_info_test_total_size=info.total_size;
		g_info_test_payload_crc32=info.payload_crc32;
		g_info_test_chunk_size=info.chunk_size;
	}
	g_info_test_done=1U;
	SysTick->CTRL=0U;
	while(1)
	{
		/* 等待 J-Link 读取上面的全局变量；本测试不会继续进入升级状态机。 */
	}
}
#endif

#if BOOT_BLOCK_ONLY_TEST
/*
 * 单块测试数据流：
 *   查询 INFO -> 请求 id=0/offset=1024/length=256 -> CRC16 校验 -> 保存到 RAM。
 * ota_transport_read_block() 只有在响应头、请求参数、结尾和 CRC16 全部正确时
 * 才返回 OTA_TRANSPORT_OK，因此 result=0 代表整条串口数据链已经通过。
 */
static void run_block_only_test(void)
{
	ota_transport_info_t info;
	ota_transport_result_t info_result=OTA_TRANSPORT_BAD_ARGUMENT;
	ota_transport_result_t read_result=OTA_TRANSPORT_BAD_ARGUMENT;

	info.firmware_version=0U;
	info.total_size=0U;
	info.payload_crc32=0U;
	info.chunk_size=0U;
	if(ota_transport_begin(&c3_transport_usart))
	{
		info_result=ota_transport_get_info(&c3_transport_usart,&info);
		if(info_result==OTA_TRANSPORT_OK
			&& info.total_size>=PAGE_SIZE+STMOTA_DEFAULT_CHUNK_SIZE)
		{
			read_result=ota_transport_read_block(&c3_transport_usart,
				g_block_test_request_id,g_block_test_offset,
				(uint16_t)g_block_test_length,(uint8_t *)g_block_test_data);
		}
	}
	g_block_test_info_result=(uint32_t)info_result;
	g_block_test_read_result=(uint32_t)read_result;
	g_block_test_done=1U;
	SysTick->CTRL=0U;
	while(1)
	{
		/* 只等待 J-Link 读取 RAM，绝不进入事务或 Flash 写入流程。 */
	}
}
#endif

#if BOOT_TRANSACTION_ONLY_TEST
/*
 * 这个诊断专门证明“先记录危险状态，再允许碰 App”的第一步可以可靠完成。
 * 本函数没有调用 flash_write_data()，所以无论事务测试成功还是失败，v3 App
 * 的包头、向量表和程序内容都保持不变。
 */
static void run_transaction_only_test(void)
{
	ota_transaction_info_t transaction;
	uint8_t start_result;
	uint8_t load_result;

	start_result=ota_transaction_start(4U,40824U,0x542BA2C3UL);
	load_result=ota_transaction_load_latest(&transaction);
	g_transaction_test_start_result=start_result;
	g_transaction_test_load_result=load_result;
	if(load_result)
	{
		g_transaction_test_state=(uint32_t)transaction.state;
		g_transaction_test_sequence=transaction.sequence;
		g_transaction_test_version=transaction.firmware_version;
		g_transaction_test_total_size=transaction.total_size;
		g_transaction_test_payload_crc32=transaction.payload_crc32;
	}
	g_transaction_test_done=1U;

	/* 第一次停点：等待 J-Link 核对 RAM 变量和 Flash 中的 32 字节原始记录。 */
	while(g_transaction_test_continue==0U)
	{
		/* volatile 变量会在每次循环重新读取，所以 J-Link 写 1 后能够继续。 */
	}

	g_transaction_test_clear_result=ota_transaction_clear();
	g_transaction_test_cleanup_done=1U;
	while(1)
	{
		/* 第二次停点：等待 J-Link 确认事务页已经恢复为全 0xFF。 */
	}
}
#endif

#if BOOT_BLOCK_RETRY_TEST
/*
 * 使用和正式下载相同的最多 3 次策略，但不调用 c3_download_range()，因为后者
 * 成功后会继续写 Flash。本诊断只关心“错误块被拒绝、同一请求随后能成功”。
 */
static void run_block_retry_test(void)
{
	ota_transport_info_t info;
	ota_transport_result_t info_result=OTA_TRANSPORT_BAD_ARGUMENT;
	ota_transport_result_t read_result=OTA_TRANSPORT_BAD_ARGUMENT;
	uint8_t attempt;

	info.firmware_version=0U;
	info.total_size=0U;
	info.payload_crc32=0U;
	info.chunk_size=0U;
	if(ota_transport_begin(&c3_transport_usart))
	{
		info_result=ota_transport_get_info(&c3_transport_usart,&info);
		if(info_result==OTA_TRANSPORT_OK
			&& info.total_size>=PAGE_SIZE+STMOTA_DEFAULT_CHUNK_SIZE)
		{
			for(attempt=0U;attempt<STMOTA_REQUEST_MAX_RETRY;attempt++)
			{
				read_result=ota_transport_read_block(&c3_transport_usart,
					g_block_retry_test_request_id,g_block_retry_test_offset,
					(uint16_t)g_block_retry_test_length,
					(uint8_t *)g_block_retry_test_data);
				g_block_retry_test_attempts=attempt+1U;
				if(attempt==0U)
					g_block_retry_test_first_result=(uint32_t)read_result;
				if(read_result==OTA_TRANSPORT_OK)
					break;
			}
		}
	}
	g_block_retry_test_info_result=(uint32_t)info_result;
	g_block_retry_test_final_result=(uint32_t)read_result;
	g_block_retry_test_done=1U;
	SysTick->CTRL=0U;
	while(1)
	{
		/* 等待 J-Link 读取重试次数、两次结果以及最终正确的 RAM 数据。 */
	}
}
#endif

#if BOOT_FLAG_CLEAR_TEST
/*
 * 这个测试不初始化 C3、不下载固件，也不调用 flash_write_data()。
 * 唯一允许改变的 Flash 范围是请求页 0x08003C00~0x08003FFF。
 */
static void run_flag_clear_test(void)
{
	uint32_t raw_status=0xFFFFFFFFUL;

	g_flag_clear_test_before=*(const volatile uint32_t *)OTA_REQUEST_ADDR;
	g_flag_clear_test_result=(uint32_t)flash_clear_flag_with_status(
		OTA_REQUEST_ADDR,&raw_status);
	g_flag_clear_test_raw_status=raw_status;
	g_flag_clear_test_after=*(const volatile uint32_t *)OTA_REQUEST_ADDR;
	/* 前面所有结果均已保存后再置完成标志，J-Link 看到 1 才可以开始读取。 */
	g_flag_clear_test_done=1U;

	while(1)
	{
		/* 固定停在这里，防止随后进入正式升级或跳转 App，方便保留诊断现场。 */
	}
}
#endif

void boot_diagnostics_run(void)
{
#if BOOT_INFO_ONLY_TEST || BOOT_BLOCK_ONLY_TEST || BOOT_TRANSACTION_ONLY_TEST \
    || BOOT_BLOCK_RETRY_TEST || BOOT_FLAG_CLEAR_TEST || BOOT_USART_BRIDGE_TEST
	usart_init(&update_usart);
#endif
#if BOOT_USART_BRIDGE_TEST
	run_usart_bridge_test();
#endif
#if BOOT_INFO_ONLY_TEST
	run_info_only_test();
#endif
#if BOOT_BLOCK_ONLY_TEST
	run_block_only_test();
#endif
#if BOOT_TRANSACTION_ONLY_TEST
	run_transaction_only_test();
#endif
#if BOOT_BLOCK_RETRY_TEST
	run_block_retry_test();
#endif
#if BOOT_FLAG_CLEAR_TEST
	run_flag_clear_test();
#endif
}
