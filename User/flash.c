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

static void flash_erase_flag_page(uint32_t add)
{
	/* 这里只允许擦除 OTA 请求页，防止错误地址擦到 Boot 或 App。 */
	if(add>=OTA_FLAG_ADDR_END || add<OTA_FLAG_ADDR)
		return;

	FLASH_Unlock();					// Flash 默认禁止写入，操作前先解锁
	FLASH_Status status=FLASH_ErasePage(add);		// STM32 擦除的最小单位是整页
	if(status!=FLASH_COMPLETE)
		return;
	FLASH_Lock();						// 操作完成后重新上锁，降低误写风险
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

void flash_write_data(uint32_t add,const volatile uint8_t* data,uint32_t len)
{
	/* 所有升级数据都必须落在单一 App 区，Boot 和两个状态页绝不能被覆盖。 */
	if(add+len>APP_ADDR_END || add<APP_ADDR)
		return;
	FLASH_Unlock();
	uint32_t i=0;
	while(i<len)
	{
		/* 地址向下按 1KB 对齐，得到当前字节所在 Flash 页的起始地址。 */
		uint32_t page=add & ~(PAGE_SIZE-1);
		if(page != cur_page)
		{
			/* 第一次进入新页时擦一次；随后写入同页的其他数据块时不再擦。 */
			FLASH_Status status=FLASH_ErasePage(page);{if(status!=FLASH_COMPLETE){FLASH_Lock();;return;}}
			cur_page=page;
		}
		/* STM32F1 每次最少写半字（16 位），所以把两个 8 位数据拼成一个半字。 */
		uint16_t half=data[i];
		if(i+1<len)	half |= (uint16_t)data[i+1]<<8;
		else half |= 0xff00;	// 最后一块若为奇数字节，高 8 位保持 Flash 擦除态 0xFF
		FLASH_Status status=FLASH_ProgramHalfWord(add,half);{if(status!=FLASH_COMPLETE){FLASH_Lock();;return;}}
		i+=2;
		add+=2;
	}
	FLASH_Lock();						//上锁
}

void flash_clear_flag(uint32_t add)
{
	flash_erase_flag_page(add);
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
