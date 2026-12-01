#ifndef OTA_TRANSACTION_H_
#define OTA_TRANSACTION_H_

#include "stm32f10x.h"

/*
 * OTA 事务页用于回答一个关键问题：
 * “上次升级是否已经开始破坏 App，但还没有完整校验成功？”
 *
 * 只要最新有效状态是 WRITING 或 VERIFYING，Boot 就绝不能跳转 App。
 * 每条记录固定 32 字节并追加写入，不能把 Flash 地址强转成 C 结构体。
 */
#define OTA_TRANSACTION_RECORD_SIZE              32U			//每个槽32字节
#define OTA_TRANSACTION_SLOT_COUNT                32U			//32个槽

#define OTA_TRANSACTION_RECORD_MAGIC      0x4A4C5458UL
#define OTA_TRANSACTION_RECORD_SCHEMA             1U
#define OTA_TRANSACTION_COMMIT_MAGIC      0xA55A3CC3UL

/* 下面是每个字段在 32 字节记录内的固定偏移，全部整数按小端保存。 */
#define OTA_TRANSACTION_MAGIC_OFFSET               0U
#define OTA_TRANSACTION_SCHEMA_OFFSET              4U
#define OTA_TRANSACTION_STATE_OFFSET               6U
#define OTA_TRANSACTION_SEQUENCE_OFFSET            8U
#define OTA_TRANSACTION_FW_VERSION_OFFSET         12U
#define OTA_TRANSACTION_TOTAL_SIZE_OFFSET         16U
#define OTA_TRANSACTION_PAYLOAD_CRC32_OFFSET      20U
#define OTA_TRANSACTION_RECORD_CRC32_OFFSET       24U
#define OTA_TRANSACTION_COMMIT_OFFSET             28U

typedef enum
{
	OTA_TRANSACTION_STATE_NONE=0,
	OTA_TRANSACTION_STATE_WRITING=1,
	OTA_TRANSACTION_STATE_VERIFYING=2,
	OTA_TRANSACTION_STATE_VALID=3
}ota_transaction_state_t;

/*
 * 这是解析到 RAM 后方便业务代码使用的语义结构体。
 * 它不代表 Flash 中的物理布局，因此不能直接 memcpy 到事务页。
 */
typedef struct
{
	ota_transaction_state_t state;
	uint32_t sequence;
	uint32_t firmware_version;
	uint32_t total_size;
	uint32_t payload_crc32;
}ota_transaction_info_t;

/* 扫描整页并返回 sequence 最大的有效记录；没有有效记录时返回 0。 */
uint8_t ota_transaction_load_latest(ota_transaction_info_t *info);

/* 判断事务是否仍处于 WRITING 或 VERIFYING。 */
uint8_t ota_transaction_is_unfinished(const ota_transaction_info_t *transaction);

/*
 * 开始一次新升级：先擦事务页，再把 WRITING 作为第 0 条记录可靠提交。
 * 调用本函数时旧 App 必须仍然完整，因为擦页后、提交前断电会暂时没有事务记录。
 */
uint8_t ota_transaction_start(uint32_t firmware_version,
	uint32_t total_size,uint32_t payload_crc32);

/* 只允许 WRITING -> VERIFYING -> VALID，状态与固件摘要不允许中途改变。 */
uint8_t ota_transaction_append_state(ota_transaction_state_t next_state);

/*
 * 擦除事务页。只有完整 App 已验证有效，或旧 App 尚未被破坏时才允许调用。
 * 当前接口返回 1 表示擦除成功，0 表示 Flash 操作失败。
 */
uint8_t ota_transaction_clear(void);

#endif
