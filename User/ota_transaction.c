#include "ota_transaction.h"
#include "flash.h"


/* 把 16/32 位整数显式写成小端字节，避免依赖结构体对齐和编译器布局。 */
static void record_write_le16(uint8_t *record,uint32_t offset,uint16_t value)
{
	record[offset]=(uint8_t)value;
	record[offset+1U]=(uint8_t)(value>>8);
}

static void record_write_le32(uint8_t *record,uint32_t offset,uint32_t value)
{
	record[offset]=(uint8_t)value;
	record[offset+1U]=(uint8_t)(value>>8);
	record[offset+2U]=(uint8_t)(value>>16);
	record[offset+3U]=(uint8_t)(value>>24);
}

static uint16_t flash_read_le16(uint32_t address)
{
	const volatile uint8_t *p=(const volatile uint8_t *)address;
	return (uint16_t)p[0] | ((uint16_t)p[1]<<8);
}

static uint32_t flash_read_le32(uint32_t address)
{
	const volatile uint8_t *p=(const volatile uint8_t *)address;
	return (uint32_t)p[0] | ((uint32_t)p[1]<<8)
		| ((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24);
}

/* 与固件头相同的 CRC-32/ISO-HDLC，但输入来自 RAM 中待写入的记录。 */
static uint32_t record_crc32(const uint8_t *data,uint32_t len)
{
	uint32_t crc=OTA_IMAGE_CRC32_INIT;
	uint32_t i;
	uint8_t bit;

	for(i=0U;i<len;i++)
	{
		crc^=data[i];
		for(bit=0U;bit<8U;bit++)
		{
			if((crc & 1U)!=0U)
				crc=(crc>>1)^OTA_IMAGE_CRC32_POLY_REFLECTED;
			else
				crc>>=1;
		}
	}
	return crc^OTA_IMAGE_CRC32_XOR_OUT;
}

//OTA_TRANSACTION_STATE_OFFSET合理性，必须在1，2，3
static uint8_t transaction_state_is_valid(uint16_t state)
{
	return state==(uint16_t)OTA_TRANSACTION_STATE_WRITING
		|| state==(uint16_t)OTA_TRANSACTION_STATE_VERIFYING
		|| state==(uint16_t)OTA_TRANSACTION_STATE_VALID;
}

/*
 * commit 必须最先检查。一次记录即使前 28 字节都写好了，只要最后提交标记
 * 没有完整写入，就一律看成断电留下的无效记录。
 */
static uint8_t transaction_record_decode(uint32_t address,ota_transaction_info_t *info)
{
	uint16_t raw_state;
	uint32_t total_size;

	if(flash_read_le32(address+OTA_TRANSACTION_COMMIT_OFFSET)		//先验 commit（偏移 28）
		!=OTA_TRANSACTION_COMMIT_MAGIC)
		return 0U;
	if(flash_read_le32(address+OTA_TRANSACTION_MAGIC_OFFSET)
		!=OTA_TRANSACTION_RECORD_MAGIC)
		return 0U;
	if(flash_read_le16(address+OTA_TRANSACTION_SCHEMA_OFFSET)
		!=OTA_TRANSACTION_RECORD_SCHEMA)
		return 0U;
	if(flash_calc_crc(address,OTA_TRANSACTION_RECORD_CRC32_OFFSET)
		!=flash_read_le32(address+OTA_TRANSACTION_RECORD_CRC32_OFFSET))
		return 0U;

	raw_state=flash_read_le16(address+OTA_TRANSACTION_STATE_OFFSET);		//偏移6 (2B)，必须是 1/2/3 之一
	if(!transaction_state_is_valid(raw_state))		//状态合法，w,v,value
		return 0U;
	total_size=flash_read_le32(address+OTA_TRANSACTION_TOTAL_SIZE_OFFSET);
	if(total_size<(OTA_IMAGE_HEADER_SIZE+8U)		//偏移16 (4B)，必须落在 [256+8, 0xC000] 区间
		|| total_size>OTA_IMAGE_MAX_TOTAL_SIZE)		//0x4100
		return 0U;
	//把内容搬到 RAM 语义结构体
	if(info!=0)
	{
		info->state=(ota_transaction_state_t)raw_state;
		info->sequence=flash_read_le32(address+OTA_TRANSACTION_SEQUENCE_OFFSET);
		info->firmware_version=flash_read_le32(address+OTA_TRANSACTION_FW_VERSION_OFFSET);
		info->total_size=total_size;
		info->payload_crc32=flash_read_le32(address+OTA_TRANSACTION_PAYLOAD_CRC32_OFFSET);
	}
	return 1U;
}

//查询上次升级进行到哪个状态了
uint8_t ota_transaction_load_latest(ota_transaction_info_t *info)	
{
	ota_transaction_info_t candidate;
	ota_transaction_info_t latest;
	uint32_t slot;
	uint8_t found=0U;

	if(info==0)
		return 0U;

	/*
	 * 不在遇到第一条坏记录时停止：坏记录可能只是一次撕裂写，后面的槽仍可能
	 * 保存下一次启动后追加的有效记录。
	 */
	for(slot=0U;slot<OTA_TRANSACTION_SLOT_COUNT;slot++)		//逐个槽检查
	{
		uint32_t address=OTA_TRANSACTION_ADDR
			+slot*OTA_TRANSACTION_RECORD_SIZE;
		if(transaction_record_decode(address,&candidate)		//这个槽的数据有没有commit（有效）
			&& (!found || candidate.sequence>latest.sequence))	//找首个有效或者有效且状态更新的
		{
			latest=candidate;
			found=1U;
		}
	}

	if(found)
		*info=latest;
	return found;
}

/* 全 0xFF 才是真正空槽；写了一半的槽不能再次覆盖，只能跳过去。 */
static uint8_t transaction_slot_is_erased(uint32_t address)
{
	uint32_t offset;
	for(offset=0U;offset<OTA_TRANSACTION_RECORD_SIZE;offset++)
	{
		if(*(const volatile uint8_t *)(address+offset)!=0xFFU)
			return 0U;
	}
	return 1U;
}

/* 找到第一个没有被写入的槽 */
static uint8_t transaction_find_erased_slot(uint32_t *address)
{
	uint32_t slot;
	if(address==0)
		return 0U;
	for(slot=0U;slot<OTA_TRANSACTION_SLOT_COUNT;slot++)
	{
		uint32_t candidate=OTA_TRANSACTION_ADDR
			+slot*OTA_TRANSACTION_RECORD_SIZE;
		if(transaction_slot_is_erased(candidate))
		{
			*address=candidate;
			return 1U;
		}
	}
	return 0U;
}

//建立升级状态事务页
static void transaction_build_record(uint8_t *record,
	const ota_transaction_info_t *info)
{
	uint32_t offset;
	for(offset=0U;offset<OTA_TRANSACTION_RECORD_SIZE;offset++)
		record[offset]=0xFFU;
//升级状态事务页，根据每个状态的偏移量，写入record数组
	record_write_le32(record,OTA_TRANSACTION_MAGIC_OFFSET,	
		OTA_TRANSACTION_RECORD_MAGIC);				//magic 0x4A4C5458
	record_write_le16(record,OTA_TRANSACTION_SCHEMA_OFFSET,
		OTA_TRANSACTION_RECORD_SCHEMA);				//SCHEMA 1
	record_write_le16(record,OTA_TRANSACTION_STATE_OFFSET,
		(uint16_t)info->state);								//STATE  WRITING=1 / VERIFYING=2 / VALID=3
	record_write_le32(record,OTA_TRANSACTION_SEQUENCE_OFFSET,info->sequence);	//SEQUENCE  每次追加状态 +1
	record_write_le32(record,OTA_TRANSACTION_FW_VERSION_OFFSET,
		info->firmware_version);							//FW_VERSION  固件版本
	record_write_le32(record,OTA_TRANSACTION_TOTAL_SIZE_OFFSET,info->total_size); //TOTAL_SIZE 固件包总长
	record_write_le32(record,OTA_TRANSACTION_PAYLOAD_CRC32_OFFSET,
		info->payload_crc32);									//PAYLOAD_CRC32  固件 payload 的 CRC
	record_write_le32(record,OTA_TRANSACTION_RECORD_CRC32_OFFSET,
		record_crc32(record,OTA_TRANSACTION_RECORD_CRC32_OFFSET));	//RECORD_CRC32  对偏移 0~23 这 24 字节算的 CRC
	record_write_le32(record,OTA_TRANSACTION_COMMIT_OFFSET,
		OTA_TRANSACTION_COMMIT_MAGIC);				//COMMIT  0xA55A3CC3
}

static uint8_t transaction_program_halfword(uint32_t address,
	const uint8_t *record,uint32_t offset)
{
	uint16_t halfword=(uint16_t)record[offset]
		| ((uint16_t)record[offset+1U]<<8);
	return FLASH_ProgramHalfWord(address+offset,halfword)==FLASH_COMPLETE;
}

static uint8_t transaction_append_record(const ota_transaction_info_t *info)
{
	uint8_t record[OTA_TRANSACTION_RECORD_SIZE];
	uint32_t address;
	uint32_t offset;
	//参数合法校验
	if(info==0 || !transaction_state_is_valid((uint16_t)info->state)
		|| info->total_size<(OTA_IMAGE_HEADER_SIZE+8U)
		|| info->total_size>OTA_IMAGE_MAX_TOTAL_SIZE)
		return 0U;
	if(!transaction_find_erased_slot(&address))
		return 0U;

	transaction_build_record(record,info);
	FLASH_Unlock();
	FLASH_ClearFlag(FLASH_FLAG_EOP | FLASH_FLAG_PGERR | FLASH_FLAG_WRPRTERR);

	/*
	 * 先写偏移 0~27 的数据与 CRC。偏移 28~31 的 commit 故意留到最后，
	 * 所以这里任意时刻断电都不会把半条记录误认为有效。
	 */
	for(offset=0U;offset<OTA_TRANSACTION_COMMIT_OFFSET;offset+=2U)
	{
		if(!transaction_program_halfword(address,record,offset))
		{
			FLASH_Lock();
			return 0U;
		}
	}
	for(offset=OTA_TRANSACTION_COMMIT_OFFSET;
		offset<OTA_TRANSACTION_RECORD_SIZE;offset+=2U)
	{
		if(!transaction_program_halfword(address,record,offset))
		{
			FLASH_Lock();
			return 0U;
		}
	}
	FLASH_Lock();

	/* 写后再从 Flash 解码一次，不能只凭库函数返回成功就提交业务状态。 */
	return transaction_record_decode(address,0);
}

uint8_t ota_transaction_clear(void)
{
	FLASH_Status status;
	FLASH_Unlock();
	FLASH_ClearFlag(FLASH_FLAG_EOP | FLASH_FLAG_PGERR | FLASH_FLAG_WRPRTERR);
	status=FLASH_ErasePage(OTA_TRANSACTION_ADDR);
	FLASH_Lock();
	return status==FLASH_COMPLETE;
}

uint8_t ota_transaction_start(uint32_t firmware_version,
	uint32_t total_size,uint32_t payload_crc32)
{
	ota_transaction_info_t info;

	if(total_size<(OTA_IMAGE_HEADER_SIZE+8U)
		|| total_size>OTA_IMAGE_MAX_TOTAL_SIZE)
		return 0U;
	/*
	 * 先擦事务页，再提交 WRITING。调用者必须等本函数返回 1 后才碰 App，
	 * 这正是“先落盘危险状态，再执行破坏性写入”的核心顺序。
	 */
	if(!ota_transaction_clear())		
		return 0U;
	info.state=OTA_TRANSACTION_STATE_WRITING;
	info.sequence=0U;
	info.firmware_version=firmware_version;
	info.total_size=total_size;
	info.payload_crc32=payload_crc32;
	return transaction_append_record(&info);		//写入flash
}

uint8_t ota_transaction_append_state(ota_transaction_state_t next_state)
{
	ota_transaction_info_t latest;
	ota_transaction_info_t next;
	// 1. 先读出当前最新记录
	if(!ota_transaction_load_latest(&latest) || latest.sequence==0xFFFFFFFFUL)
		return 0U;
	/* 只接受相邻的单向状态转换，不能跳过 VERIFYING，也不能从 VALID 倒退。 */
	// 2. 强制状态机只允许相邻单向转换
	if((latest.state==OTA_TRANSACTION_STATE_WRITING
		&& next_state!=OTA_TRANSACTION_STATE_VERIFYING)
		|| (latest.state==OTA_TRANSACTION_STATE_VERIFYING
		&& next_state!=OTA_TRANSACTION_STATE_VALID)
		|| latest.state==OTA_TRANSACTION_STATE_VALID)
		return 0U;
	// 3. 复制最新记录，改 state，sequence+1，追加到新空槽
	next=latest;
	next.state=next_state;
	next.sequence=latest.sequence+1U;
	return transaction_append_record(&next);
}

/* 共用进度判断，不决定从哪个通道升级。 */
uint8_t ota_transaction_is_unfinished(const ota_transaction_info_t *transaction)
{
	return transaction!=0
		&& (transaction->state==OTA_TRANSACTION_STATE_WRITING
			|| transaction->state==OTA_TRANSACTION_STATE_VERIFYING);
}
