#include "flash.h"

static uint32_t cur_page = 0xffffffff;	// 跨 chunk 记忆已擦页，避免每块都重擦

void flash_write_begin(void)	// 新升级开始，重置已擦页状态
{
	cur_page = 0xffffffff;
}

static void flash_erase_flag_page(uint32_t add)
{
	if(add>=OTA_FLAG_ADDR_END || add<OTA_FLAG_ADDR)		//边界保护
		return;

	FLASH_Unlock();					//解锁
	FLASH_Status status=FLASH_ErasePage(add);		//页擦除
	if(status!=FLASH_COMPLETE)
		return;
	FLASH_Lock();						//上锁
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
	if(add+len>APP_ADDR_END || add<APP_ADDR)		//边界保护
		return;
	FLASH_Unlock();					//解锁
	uint32_t i=0;
	while(i<len)
	{
		uint32_t page=add & ~(PAGE_SIZE-1);			//当前页起始地址
		if(page != cur_page)
		{
			FLASH_Status status=FLASH_ErasePage(page);{if(status!=FLASH_COMPLETE){FLASH_Lock();;return;}}
			cur_page=page;
		}
		uint16_t half=data[i];
		if(i+1<len)	half |= (uint16_t)data[i+1]<<8;		//偶数
		else half |= 0xff00;	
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
	uint32_t crc=0xffffffff;
	for(uint32_t i=0;i<len;i++)
	{
		crc^=*(volatile uint8_t*)(add+i);
		for(uint8_t j=0;j<8;j++)
		{
			if(crc & 1) crc=(crc>>1)^0xEDB88320;		//奇数
			else crc=crc>>1;		//偶数
		}
	}
	return crc^0xffffffff;
}
