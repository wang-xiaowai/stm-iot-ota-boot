#include "flash.h"

/*
 * STM32F103C8 的 Flash 每页 1KB，但串口每次只传约 256 字节。
 * 因此同一页会收到多块数据，必须记住当前已经擦过的页，不能每块都重新擦除。
 */
static uint32_t cur_page = 0xffffffff;

/* 每次收到 START 帧后调用，表示新升级尚未擦除任何 App 页。 */
void flash_write_begin(void)
{
	cur_page = 0xffffffff;
}

static uint8_t flash_erase_flag_page(uint32_t add,uint32_t *raw_status)
{
	FLASH_Status status;
	/*
	 * 先写入一个“不曾调用底层擦除”的哨兵值。如果地址检查提前失败，
	 * J-Link 看到 0xFFFFFFFF 就知道问题发生在边界检查，而不是 Flash 控制器。
	 */
	if(raw_status!=0)
		*raw_status=0xFFFFFFFFUL;
	/* 这里只允许擦除 OTA 请求页，防止错误地址擦到 Boot 或 App。 */
	if(add>=OTA_FLAG_ADDR_END || add<OTA_FLAG_ADDR)
		return 0U;

	FLASH_Unlock();					// Flash 默认禁止写入，操作前先解锁
	FLASH_ClearFlag(FLASH_FLAG_EOP | FLASH_FLAG_PGERR | FLASH_FLAG_WRPRTERR);
	status=FLASH_ErasePage(add);		// STM32 擦除的最小单位是整页
	FLASH_Lock();						// 操作完成后重新上锁，降低误写风险
	/* 保留未经压缩的库函数状态；布尔返回值仍供正常业务代码快速判断。 */
	if(raw_status!=0)
		*raw_status=(uint32_t)status;
	return status==FLASH_COMPLETE;
}
#if(0)
static void flash_write_halfword(uint32_t add,uint16_t data)
{
	if(add>=APP_ADDR_END || add<APP_ADDR)		//边界保护
		return;
	FLASH_Unlock();					//解锁
	FLASH_Status status=FLASH_ProgramHalfWord(add,data);
	if(status!=FLASH_COMPLETE)
		return;
	FLASH_Lock();						//上锁
}
#endif

uint8_t flash_write_data(uint32_t add,const volatile uint8_t* data,uint32_t len)
{
	uint32_t start_add=add;
	uint32_t i=0U;
	FLASH_Status status;

	/* 所有升级数据都必须落在单一 App 区，Boot 和两个状态页绝不能被覆盖。 */
	if(data==0 || len==0U || add<APP_ADDR || add>=APP_ADDR_END
		|| len>APP_ADDR_END-add || (add & 1U)!=0U)
		return 0U;
	FLASH_Unlock();
	FLASH_ClearFlag(FLASH_FLAG_EOP | FLASH_FLAG_PGERR | FLASH_FLAG_WRPRTERR);
	while(i<len)
	{
		/* 地址向下按 1KB 对齐，得到当前字节所在 Flash 页的起始地址。 */
		uint32_t page=add & ~(PAGE_SIZE-1);
		if(page != cur_page)
		{
			/* 第一次进入新页时擦一次；随后写入同页的其他数据块时不再擦。 */
			status=FLASH_ErasePage(page);
			if(status!=FLASH_COMPLETE)
			{
				FLASH_Lock();
				return 0U;
			}
			cur_page=page;
		}
		/* STM32F1 每次最少写半字（16 位），所以把两个 8 位数据拼成一个半字。 */
		uint16_t half=data[i];
		if(i+1<len)	half |= (uint16_t)data[i+1]<<8;
		else half |= 0xff00;	// 最后一块若为奇数字节，高 8 位保持 Flash 擦除态 0xFF
		status=FLASH_ProgramHalfWord(add,half);
		if(status!=FLASH_COMPLETE)
		{
			FLASH_Lock();
			return 0U;
		}
		i+=2;
		add+=2;
	}
	FLASH_Lock();						//上锁

	/*
	 * 库函数返回成功仍不够：供电波动或地址错误都可能造成实际数据不一致。
	 * 每块最多 256 字节，立即逐字节回读的时间很短，却能在进入 VERIFYING 前
	 * 尽早发现问题，并让上层停止提交有效状态。
	 */
	for(i=0U;i<len;i++)
	{
		if(*(const volatile uint8_t *)(start_add+i)!=data[i])
			return 0U;
	}
	return 1U;
}

uint8_t flash_clear_flag(uint32_t add)
{
	/* 正常升级只关心成功或失败，因此不需要保存原始状态。 */
	return flash_erase_flag_page(add,0);
}

uint8_t flash_clear_flag_with_status(uint32_t add,uint32_t *raw_status)
{
	/* 诊断入口复用同一个内部实现，避免出现“测试代码和生产代码不是同一路径”。 */
	return flash_erase_flag_page(add,raw_status);
}

uint32_t flash_calc_crc(uint32_t add,uint32_t len)
{
	/*
	 * CRC-32/ISO-HDLC：初值和最终异或都是 0xFFFFFFFF，反射多项式为 0xEDB88320。
	 * 参数必须与 Python 打包工具完全一致，否则同一份固件会得到不同校验值。
	 */
	uint32_t crc=0xffffffff;
	for(uint32_t i=0;i<len;i++)
	{
		crc^=*(volatile uint8_t*)(add+i);
		for(uint8_t j=0;j<8;j++)
		{
			if(crc & 1) crc=(crc>>1)^0xEDB88320;	// 最低位为 1，需要异或多项式
			else crc=crc>>1;							// 最低位为 0，只右移
		}
	}
	return crc^0xffffffff;
}
