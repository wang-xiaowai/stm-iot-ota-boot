#include "stm32f10x.h"                  // Device header
#include "flash.h"
#include "usart.h"
#include "ota_transaction.h"
#include "ota_transport.h"
#include "ota_transport_protocol.h"

typedef void(*PFunc)(void);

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

/*
 * OTA fault-injection points are compiled out of the production image.
 * A diagnostic build may override BOOT_OTA_FAILPOINT from the compiler command
 * line.  The marker lets J-Link prove that Flash state was committed before a
 * reset or real power cut is applied.
 */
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

/* 五种诊断模式只能选一个，避免测试流程互相覆盖。 */
#if (BOOT_INFO_ONLY_TEST + BOOT_BLOCK_ONLY_TEST + BOOT_TRANSACTION_ONLY_TEST \
	+ BOOT_BLOCK_RETRY_TEST + BOOT_FLAG_CLEAR_TEST) > 1U
#error "Only one Boot diagnostic mode may be enabled"
#endif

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
/* Test-only transparent bridge: PC COM4/USART1 <-> ESP-AT/USART2. */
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

static void ota_test_failpoint(uint32_t point)
{
	uint32_t marker;
	if(BOOT_OTA_FAILPOINT!=point)
		return;
	marker=0x46500000UL | point;
	g_ota_failpoint_marker=marker;
	while(g_ota_failpoint_marker==marker)
	{
		/* Wait for J-Link observation followed by reset or power removal. */
	}
}
#else
#define ota_test_failpoint(point) ((void)(point))
#endif

/*
 * 下面 3 个变量只在一次升级过程中使用：
 * total_len   ：PC 将要发送的完整固件包长度（包含 256 字节固件头）。
 * write_add   ：下一批数据应写入 STM32 Flash 的地址。
 * expected_seq：下一帧应该携带的序号，用来识别丢包和重复包。
 */
static uint32_t total_len=0;
static uint32_t write_add=0;
static uint8_t  expected_seq=0;
/* 只记录上一块成功写入的长度；重发内容直接与 Flash 比较，不另占数据缓冲区。 */
static uint16_t last_written_block_length=0U;

/*
 * 固件头统一使用“小端”保存整数，例如 0x12345678 在 Flash 中依次为
 * 78 56 34 12。逐字节组合可避免 C 结构体对齐和编译器差异。
 */
static uint16_t flash_read_le16(uint32_t address)
{
	const volatile uint8_t *p=(const volatile uint8_t *)address;
	return (uint16_t)p[0] | ((uint16_t)p[1]<<8);
}

static uint32_t flash_read_le32(uint32_t address)
{
	const volatile uint8_t *p=(const volatile uint8_t *)address;
	return (uint32_t)p[0] | ((uint32_t)p[1]<<8) |
		((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24);
}

static uint8_t app_image_is_valid(void)
{
	uint32_t payload_size;
	uint32_t payload_end;
	uint32_t msp;
	uint32_t reset;

	/* 第 1 层：确认这是本项目约定的固件包，而不是随机 Flash 数据。 */
	if(flash_read_le32(APP_HEADER_ADDR+OTA_IMAGE_MAGIC_OFFSET)!=OTA_IMAGE_MAGIC)
		return 0;
	/* 固件头格式以后可能升级；Boot 只接收自己认识的第 1 版格式。 */
	if(flash_read_le16(APP_HEADER_ADDR+OTA_IMAGE_HEADER_VERSION_OFFSET)!=OTA_IMAGE_HEADER_VERSION)
		return 0;
	if(flash_read_le16(APP_HEADER_ADDR+OTA_IMAGE_HEADER_SIZE_OFFSET)!=OTA_IMAGE_HEADER_SIZE)
		return 0;
	/* 防止把其他产品、其他芯片的固件误刷到本设备。 */
	if(flash_read_le32(APP_HEADER_ADDR+OTA_IMAGE_TARGET_ID_OFFSET)!=OTA_IMAGE_TARGET_ID)
		return 0;
	/* 先校验固件头本身，确保后面读出的版本号、长度和 CRC 都可信。 */
	if(flash_calc_crc(APP_HEADER_ADDR,OTA_IMAGE_HEADER_CRC32_OFFSET)!=
		flash_read_le32(APP_HEADER_ADDR+OTA_IMAGE_HEADER_CRC32_OFFSET))
		return 0;

	/* 第 2 层：检查真正 App 程序的长度和 CRC，判断代码是否完整。 */
	payload_size=flash_read_le32(APP_HEADER_ADDR+OTA_IMAGE_PAYLOAD_SIZE_OFFSET);
	/* 向量表至少需要 MSP 和 Reset_Handler 两个 32 位入口，所以不能小于 8 字节。 */
	if(payload_size<8 || payload_size>OTA_IMAGE_MAX_PAYLOAD_SIZE)
		return 0;
	payload_end=APP_VECTOR_ADDR+payload_size;
	/* 同时检查加法溢出和 64KB Flash 上边界，绝不允许越过 App 区。 */
	if(payload_end<APP_VECTOR_ADDR || payload_end>APP_ADDR_END)
		return 0;
	if(flash_calc_crc(APP_VECTOR_ADDR,payload_size)!=
		flash_read_le32(APP_HEADER_ADDR+OTA_IMAGE_PAYLOAD_CRC32_OFFSET))
		return 0;

	/*
	 * 第 3 层：检查 Cortex-M3 向量表。
	 * 第一个字是启动后的主栈指针 MSP，必须落在本芯片 20KB SRAM 内且 8 字节对齐。
	 */
	msp=flash_read_le32(APP_VECTOR_ADDR);
	if(msp<0x20000000UL || msp>0x20005000UL || (msp & 7U)!=0)
		return 0;
	/* 第二个字是复位入口。最低位必须为 1，表示 Cortex-M 的 Thumb 指令状态。 */
	reset=flash_read_le32(APP_VECTOR_ADDR+4U);
	if((reset & 1U)==0)
		return 0;
	reset&=~1UL;
	if(reset<APP_VECTOR_ADDR || reset>=payload_end)
		return 0;

	return 1;
}

/*
 * 除了做完整固件校验，还要确认 Flash 里的版本、总长度和 payload CRC
 * 与本次 C3 INFO 完全相同，防止把旧响应或另一份固件误当成本次升级成功。
 */
static uint8_t app_image_matches_info(const ota_transport_info_t *info)
{
	uint32_t payload_size;
	if(info==0 || !app_image_is_valid())
		return 0U;
	payload_size=flash_read_le32(APP_HEADER_ADDR+OTA_IMAGE_PAYLOAD_SIZE_OFFSET);
	if(flash_read_le32(APP_HEADER_ADDR+OTA_IMAGE_FW_VERSION_OFFSET)
		!=info->firmware_version)
		return 0U;
	if(OTA_IMAGE_HEADER_SIZE+payload_size!=info->total_size)
		return 0U;
	if(flash_read_le32(APP_HEADER_ADDR+OTA_IMAGE_PAYLOAD_CRC32_OFFSET)
		!=info->payload_crc32)
		return 0U;
	return 1U;
}

void jump_to_app(void)
{
	uint32_t msp;
	PFunc reset;
	uint32_t i;

	/* 任意一项校验失败都留在 Boot，等待重新升级，不能跳进损坏的 App。 */
	if(!app_image_is_valid())
		return;
	msp=flash_read_le32(APP_VECTOR_ADDR);
	reset=(PFunc)flash_read_le32(APP_VECTOR_ADDR+4U);

	/* 先移除 Boot 遗留中断源，避免恢复 PRIMASK 后进入错误的中断入口。 */
	USART_ITConfig(update_usart.usart,USART_IT_RXNE,DISABLE);
	__disable_irq();
	SysTick->CTRL=0;
	SysTick->LOAD=0;
	SysTick->VAL=0;
	for(i=0;i<8;i++)
	{
		NVIC->ICER[i]=0xFFFFFFFFUL;
		NVIC->ICPR[i]=0xFFFFFFFFUL;
	}
	SCB->ICSR=SCB_ICSR_PENDSTCLR_Msk | SCB_ICSR_PENDSVCLR_Msk;
	/* 告诉内核：从现在开始，中断向量表位于 App 的 0x08004100。 */
	SCB->VTOR=APP_VECTOR_ADDR;
	/* 装载 App 自己的栈顶，再调用它的 Reset_Handler，效果接近一次正常复位启动。 */
	__set_MSP(msp);
	/* Cortex-M 复位默认 PRIMASK=0，App 启动代码也按这个前提运行。 */
	__enable_irq();
	reset();
}

/* INFO 查询也允许重试，避免 C3 刚启动、第一条命令没有及时处理就误判失败。 */
static uint8_t c3_query_info_with_retry(ota_transport_info_t *info)
{
	uint8_t attempt;
	ota_transport_result_t result;
	for(attempt=0U;attempt<STMOTA_REQUEST_MAX_RETRY;attempt++)
	{
		result=ota_transport_get_info(&c3_transport_usart,info);
		if(result==OTA_TRANSPORT_OK)
			return 1U;
	}
	return 0U;
}

/*
 * 下载 [range_begin, range_end) 这段固件包。
 * 同一逻辑块重试时 request_id 和 offset 均保持不变，C3 因而可以安全地重复回答。
 */
static uint8_t c3_download_range(uint32_t range_begin,uint32_t range_end,
	uint16_t chunk_size,uint32_t *request_id,uint8_t *block)
{
	uint32_t offset=range_begin;
	uint32_t remaining;
	uint16_t length;
	uint8_t attempt;
	ota_transport_result_t result;

	if(request_id==0 || block==0 || range_begin>range_end)
		return 0U;
	while(offset<range_end)
	{
		remaining=range_end-offset;
		length=(remaining<chunk_size) ? (uint16_t)remaining : chunk_size;
		result=OTA_TRANSPORT_TIMEOUT;
		for(attempt=0U;attempt<STMOTA_REQUEST_MAX_RETRY;attempt++)
		{
			result=ota_transport_read_block(&c3_transport_usart,*request_id,
				offset,length,block);
			if(result==OTA_TRANSPORT_OK)
				break;
		}
		if(result!=OTA_TRANSPORT_OK)
			return 0U;

		/* 串口块已经校验正确后才写 Flash；写后回读不一致也会立即停止。 */
		if(!flash_write_data(APP_HEADER_ADDR+offset,block,length))
			return 0U;
		offset+=length;
		(*request_id)++;
#if BOOT_OTA_FAILPOINT == BOOT_OTA_FAILPOINT_MID_WRITE
		if(range_begin==PAGE_SIZE
			&& offset>=PAGE_SIZE+(4U*STMOTA_DEFAULT_CHUNK_SIZE))
			ota_test_failpoint(BOOT_OTA_FAILPOINT_MID_WRITE);
#endif
	}
	return 1U;
}

/*
 * 按“第 0 页最后写”的固定顺序下载完整包：
 *   先写 offset 0x400 到文件末尾；
 *   最后才写 offset 0 到第 0 页末尾。
 * 这样大部分升级时间里，Flash 中都不会提前出现新固件的 magic 和向量表。
 */
static uint8_t c3_download_image(const ota_transport_info_t *info)
{
	uint8_t block[STMOTA_MAX_CHUNK_SIZE];
	uint32_t request_id=0U;
	uint32_t first_page_end;
	uint16_t chunk_size;

	if(info==0)
		return 0U;
	/*
	 * STM32F1 只能按 16 位半字写 Flash。除一个范围的最后一块外，块长必须为偶数，
	 * 所以建议长度为奇数时向下取偶数；长度 1 无法保持后续地址对齐，直接拒绝。
	 */
	chunk_size=info->chunk_size;
	if((chunk_size & 1U)!=0U)
		chunk_size--;
	if(chunk_size<2U || chunk_size>STMOTA_MAX_CHUNK_SIZE)
		return 0U;

	flash_write_begin();
	if(info->total_size>PAGE_SIZE)
	{
		if(!c3_download_range(PAGE_SIZE,info->total_size,chunk_size,
			&request_id,block))			//从PAGE_SIZE写到total_size（第1页到最后一页）
			return 0U;
	}
	first_page_end=(info->total_size<PAGE_SIZE) ? info->total_size : PAGE_SIZE;
	return c3_download_range(0U,first_page_end,chunk_size,&request_id,block);			//最后再写第0页
}

//程序写一半掉电，状态落在了WRITING(写app掉电)或VERIFYING(校验掉电)
static uint8_t transaction_is_unfinished(const ota_transaction_info_t *transaction)
{
	return transaction!=0
		&& (transaction->state==OTA_TRANSACTION_STATE_WRITING
			|| transaction->state==OTA_TRANSACTION_STATE_VERIFYING);
}

/*
 * 仅当事务状态为 VALID，且当前 App 完整性校验通过，
 * 同时版本、总长度和 payload CRC 均与事务一致时，才允许清理残留请求。
 */
static uint8_t app_matches_valid_transaction(const ota_transaction_info_t *transaction)
{
	ota_transport_info_t transaction_image_info={0};
	if(transaction==0 || transaction->state!=OTA_TRANSACTION_STATE_VALID)
		return 0U;
	transaction_image_info.firmware_version=transaction->firmware_version;
	transaction_image_info.total_size=transaction->total_size;
	transaction_image_info.payload_crc32=transaction->payload_crc32;
	return app_image_matches_info(&transaction_image_info);
}

/*
 * 执行一次 C3 拉取升级。成功时 jump_to_app() 不会返回；返回 0 表示本轮失败，
 * 调用者必须保留事务记录并进入本地救援，绝不能因为失败而清除 WRITING。
 */
static uint8_t run_c3_upgrade(void)
{
	ota_transport_info_t info;		//c3里面的缓存
	ota_transaction_info_t transaction;		//app事务页的缓存
	uint8_t has_transaction;
	uint8_t unfinished;
	uint8_t valid_transaction_matches_app;
	uint8_t cache_info_available;
	//查询上次状态
	has_transaction=ota_transaction_load_latest(&transaction);
	unfinished=has_transaction && transaction_is_unfinished(&transaction);
	/* 内部会调用 app_image_is_valid()，并核对 App 与事务记录的固件摘要。 */
	valid_transaction_matches_app=has_transaction
		&& app_matches_valid_transaction(&transaction);
	cache_info_available=ota_transport_begin(&c3_transport_usart)
		&& c3_query_info_with_retry(&info);
	/*
	 * 无可用缓存时，只有上面确认过的有效 App 才能清请求并启动。
	 * 缓存与当前 App 一致时，说明上次升级已完成，仅需收尾。
	 * 缓存为新版本时，继续下面的正常升级流程，不能被历史 VALID 拦截。
	 */
	if(!cache_info_available || (valid_transaction_matches_app && app_image_matches_info(&info)))
	{
		if(!valid_transaction_matches_app)
			return 0U;
		if(!flash_clear_flag(OTA_REQUEST_ADDR))
			return 0U;
		jump_to_app();
		return 1U;
	}
	if(unfinished)
	{
		/* 断电恢复只能继续同一份缓存，任何摘要不同都留在 Boot 等待人工救援。 */
		if(transaction.firmware_version!=info.firmware_version
			|| transaction.total_size!=info.total_size
			|| transaction.payload_crc32!=info.payload_crc32)
			return 0U;

		if(transaction.state==OTA_TRANSACTION_STATE_VERIFYING)
		{
			/* 上次可能只是在完整回读时复位；镜像已完整就不必重新擦写。 */
			if(app_image_matches_info(&info))			//比较当前app信息跟c3缓存的信息
			{
				if(!ota_transaction_append_state(OTA_TRANSACTION_STATE_VALID))
					return 0U;
				if(!flash_clear_flag(OTA_REQUEST_ADDR))
					return 0U;
				jump_to_app();
				return 1U;
			}
			/*
			 * VERIFYING 但回读失败，说明镜像并不完整。此时旧 App 已不可用，
			 * 可以安全地重新建立 WRITING 记录，再从同一 C3 缓存完整下载。
			 */
			if(!ota_transaction_start(info.firmware_version,info.total_size,
				info.payload_crc32))
				return 0U;
		}
	}
	else
	{
		/* 正常升级时禁止降级或重复刷相同版本；无有效 App 时允许救援写入。 */
		if(app_image_is_valid()
			&& info.firmware_version<=flash_read_le32(
				APP_HEADER_ADDR+OTA_IMAGE_FW_VERSION_OFFSET))
			return 0U;
		/* WRITING 必须先可靠提交，下面的下载函数才有权限擦除 App 页。 */
		if(!ota_transaction_start(info.firmware_version,info.total_size,
			info.payload_crc32))
			return 0U;
	}
	ota_test_failpoint(BOOT_OTA_FAILPOINT_WRITING_COMMITTED);

	if(!c3_download_image(&info))
		return 0U;
	if(!ota_transaction_append_state(OTA_TRANSACTION_STATE_VERIFYING))
		return 0U;
	ota_test_failpoint(BOOT_OTA_FAILPOINT_VERIFYING_COMMITTED);
	if(!app_image_matches_info(&info))
		return 0U;
	if(!ota_transaction_append_state(OTA_TRANSACTION_STATE_VALID))
		return 0U;
	if(!flash_clear_flag(OTA_REQUEST_ADDR))
		return 0U;
	jump_to_app();
	return 1U;
}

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

/* START 失败固定返回 NACK 加当前 App 版本，供 PC 输出明确的版本诊断。 */
static void send_start_nack(uint32_t current_version)
{
	uint8_t response[5];

	response[0]=0x15U;
	response[1]=(uint8_t)(current_version & 0xFFU);
	response[2]=(uint8_t)((current_version>>8) & 0xFFU);
	response[3]=(uint8_t)((current_version>>16) & 0xFFU);
	response[4]=(uint8_t)((current_version>>24) & 0xFFU);
	usart_send_bytes(&update_usart,response,(uint16_t)sizeof(response));
}

/* 停等协议只允许重发上一块；必须先识别重发，再检查新数据的剩余空间。 */
static void process_rescue_data(void)
{
	uint16_t payload_length;
	uint16_t index;
	uint32_t previous_block_address;

	if(usart_data.lenth<2U || usart_data.lenth>RX_BUF_SIZE
		|| total_len<(OTA_IMAGE_HEADER_SIZE+8U)
		|| total_len>APP_ADDR_END-APP_ADDR
		|| write_add<APP_ADDR || write_add>APP_ADDR+total_len)
	{
		NACK();
		return;
	}
	payload_length=usart_data.lenth-1U;

	/* 即使整包已写满，上一块的 ACK 丢失后仍须允许同一块重发。 */
	if(last_written_block_length!=0U
		&& rxbuf[0]==(uint8_t)(expected_seq-1U))
	{
		if(payload_length!=last_written_block_length
			|| last_written_block_length>write_add-APP_ADDR)
		{
			NACK();
			return;
		}
		previous_block_address=write_add-last_written_block_length;
		/* 序号相同还不够：长度与已写入内容也必须完全一致，才能补回 ACK。 */
		for(index=0U;index<payload_length;index++)
		{
			if(*(const volatile uint8_t *)(previous_block_address+index)!=rxbuf[index+1U])
			{
				NACK();
				return;
			}
		}
		ACK();
		return;
	}

	/* 新数据必须是期望序号且不越界；更早的旧块和超前块一律拒绝。 */
	if(rxbuf[0]!=expected_seq || payload_length>APP_ADDR+total_len-write_add)
	{
		NACK();
		return;
	}
	if(!flash_write_data(write_add,rxbuf+1,payload_length))
	{
		NACK();
		return;
	}
	last_written_block_length=payload_length;
	write_add+=payload_length;
	expected_seq++;
	ACK();
}

/* END 必须对应已接受的 START；重试时从最新事务状态继续，不能重复追加同一状态。 */
static void process_rescue_end(void)
{
	ota_transaction_info_t transaction;
	uint32_t received_package_crc;

	if(usart_data.lenth!=4U || total_len<(OTA_IMAGE_HEADER_SIZE+8U)
		|| total_len>APP_ADDR_END-APP_ADDR || write_add!=APP_ADDR+total_len)
	{
		NACK();
		return;
	}
	/* 事务中的版本和总长来自成功接受的 START，不能只相信实际包头。 */
	if(!ota_transaction_load_latest(&transaction)
		|| transaction.total_size!=total_len
		|| flash_read_le32(APP_HEADER_ADDR+OTA_IMAGE_FW_VERSION_OFFSET)
			!=transaction.firmware_version
		|| flash_read_le32(APP_HEADER_ADDR+OTA_IMAGE_PAYLOAD_SIZE_OFFSET)
			!=total_len-OTA_IMAGE_HEADER_SIZE)
	{
		NACK();
		return;
	}

	if(transaction.state==OTA_TRANSACTION_STATE_WRITING)
	{
		if(!ota_transaction_append_state(OTA_TRANSACTION_STATE_VERIFYING))
		{
			NACK();
			return;
		}
		transaction.state=OTA_TRANSACTION_STATE_VERIFYING;
	}
	else if(transaction.state!=OTA_TRANSACTION_STATE_VERIFYING
		&& transaction.state!=OTA_TRANSACTION_STATE_VALID)
	{
		NACK();
		return;
	}

	received_package_crc=(uint32_t)rxbuf[0] | (uint32_t)rxbuf[1]<<8
		| (uint32_t)rxbuf[2]<<16 | (uint32_t)rxbuf[3]<<24;
	/* 每次重试都重新核对整包 CRC、包头和 App，VALID 也不能绕过镜像校验。 */
	if(flash_calc_crc(APP_ADDR,total_len)!=received_package_crc || !app_image_is_valid())
	{
		NACK();
		return;
	}
	/* VERIFYING 可重新校验并提交；VALID 只做收尾，避免重复提交被状态机拒绝。 */
	if(transaction.state==OTA_TRANSACTION_STATE_VERIFYING
		&& !ota_transaction_append_state(OTA_TRANSACTION_STATE_VALID))
	{
		NACK();
		return;
	}
	if(!flash_clear_flag(OTA_FLAG_ADDR))
	{
		NACK();
		return;
	}
	ACK();
	jump_to_app();
}

void process_frame(void)
{
	/*
	 * 升级协议分 3 步：START 告知总长 -> DATA 分块写入 -> END 做整包校验。
	 * 每一帧处理完都会回复 ACK(0x06) 或 NACK(0x15)；START NACK 还会附带当前版本。
	 */
    switch(usart_data.cmd)
    {																								 //[LEN_L][LEN_H]
		/* START 的 DATA 长度固定为 8：4 字节总长度 + 4 字节版本号。 */
		case CMD_START:			// [AA][55][CMD_START][0x08][0x00][total_len(4B)][version(4B)][CHK]
				{
					uint32_t requested_firmware_version;
					uint32_t requested_total_length;
					uint32_t fw_magic;
					uint32_t fw_version;
					ota_transaction_info_t rescue_transaction;
					uint8_t rescue_is_recovery;
					fw_magic=flash_read_le32(APP_HEADER_ADDR);
					fw_version=(fw_magic==FW_MAGIC)
						? flash_read_le32(APP_HEADER_ADDR+OTA_IMAGE_FW_VERSION_OFFSET)
						: 0xFFFFFFFFUL;
					if(usart_data.lenth!=8U)
					{
						send_start_nack(fw_version);
						break;
					}
					/* 先解析到临时变量，拒绝新请求时保留原会话及上一块重发记录。 */
					requested_total_length=(uint32_t)rxbuf[0] | (uint32_t)rxbuf[1]<<8
						| (uint32_t)rxbuf[2]<<16 | (uint32_t)rxbuf[3]<<24;
					requested_firmware_version=(uint32_t)rxbuf[4] | (uint32_t)rxbuf[5]<<8
						| (uint32_t)rxbuf[6]<<16 | (uint32_t)rxbuf[7]<<24;
					/* 固件包不能为空，也不能超过 0x08004000~0x08010000 的 App 区。 */
					if(requested_total_length<(OTA_IMAGE_HEADER_SIZE+8U)
						|| requested_total_length>(APP_ADDR_END-APP_ADDR))
					{
						send_start_nack(fw_version);
						break;
					}
					rescue_is_recovery=ota_transaction_load_latest(&rescue_transaction)
						&& transaction_is_unfinished(&rescue_transaction);
					/*
					 * 正常情况下只允许版本号变大。若上次升级中途断电，则必须允许电脑
					 * 重新发送同版本，否则新包头已经写入后会把唯一的救援通路堵死。
					 */
						if(!rescue_is_recovery && fw_magic==FW_MAGIC
							&& requested_firmware_version<=fw_version)
						{
							send_start_nack(fw_version);
							break;
						}
					/*
					 * 旧救援协议的 START 没带 payload CRC，只能暂存 0；但 WRITING 仍必须
					 * 在擦 App 前提交，从而保证救援升级中途断电时 Boot 不会跳残缺 App。
					 */
					if(!ota_transaction_start(requested_firmware_version,requested_total_length,0U))
					{
						send_start_nack(fw_version);
						break;
					}
					/* 校验通过且 WRITING 提交成功后，再一起切换到新会话。 */
					total_len=requested_total_length;
					write_add=APP_ADDR;
					expected_seq=0U;
					last_written_block_length=0U;
					flash_write_begin();
					ACK();
					break;
				}
		/* 固件头已经是整包开头，所以第 0 个 DATA 块自然会先写入 magic、版本等字段。 */
		case CMD_DATA: // [AA][55][CMD_DATA][LEN_L][LEN_H][seq][固件数据...][CHK]
			process_rescue_data();
			break;
		/* END 的 DATA 长度固定为 4，只携带完整固件包的 CRC32。 */
		case CMD_END: // [AA][55][CMD_END][0x04][0x00][crc32(4B)][CHK]
			process_rescue_end();
			break;
    }
}

int main()
{
	ota_transaction_info_t transaction;
	uint8_t unfinished;

	/* USART1：PA9(TX)、PA10(RX)、115200；开始时先不打开旧帧接收中断。 */
	usart_init(&update_usart);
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
	unfinished=ota_transaction_load_latest(&transaction)
		&& transaction_is_unfinished(&transaction);

	/* 
	 * 有升级请求，或者上次已进入 WRITING/VERIFYING 后断电，都先尝试从 C3 恢复。
	 * C3 查询失败不会擦除旧 App；若已是未完成事务，也绝不会绕过状态跳 App。
	 */
	if((*(volatile uint32_t*)OTA_FLAG_ADDR)==OTA_FLAG_MAGIC || unfinished)
	{
		(void)run_c3_upgrade();
		/* 失败响应可能还剩几个迟到字节，切回 AA55 救援解析器前先排空。 */
		if((SysTick->CTRL & SysTick_CTRL_ENABLE_Msk)!=0U)
			usart_discard_received_bytes(&update_usart);
	}
	else if(app_image_is_valid())
	{
		jump_to_app();		// App 完整有效就启动；无效则留在 Boot 等待救援升级
	}

	/* C3 本轮不可用或镜像不匹配时，关闭轮询时基，回到电脑直连救援协议。 */
	SysTick->CTRL=0U;
	usart_interrupt_init(&update_usart);
	/* 前面没有成功跳转时，Boot 会一直在这里接收本地救援帧。 */
	while(1)
	{
		if(rx_flag)
		{
			rx_flag=0;
			process_frame();
		}
	}
}

