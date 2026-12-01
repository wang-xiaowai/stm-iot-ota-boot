#ifndef OTA_PROGRESS_H_
#define OTA_PROGRESS_H_

#include <stdint.h>
#include "ota_image.h"

/* 待审查模块：将来替换旧事务格式，不能与 ota_transaction 同时操作此页。 */
#define OTA_PROGRESS_ADDR          0x08003800UL
#define OTA_PROGRESS_SIZE          1024U
#define OTA_PROGRESS_APP_ADDR      0x08004000UL
#define OTA_PROGRESS_PAGE_SIZE     1024U
#define OTA_PROGRESS_HEADER_SIZE   32U
#define OTA_PROGRESS_RECORD_SIZE   16U
#define OTA_PROGRESS_SLOT_COUNT    62U
#define OTA_PROGRESS_MAX_PAGES     48U
#define OTA_PROGRESS_NO_PAGE       0xFFFFU

#if OTA_PROGRESS_HEADER_SIZE + OTA_PROGRESS_SLOT_COUNT * OTA_PROGRESS_RECORD_SIZE != OTA_PROGRESS_SIZE
#error "升级进度页的页头和日志槽必须恰好占满一页"
#endif
#if OTA_IMAGE_MAX_TOTAL_SIZE > OTA_PROGRESS_MAX_PAGES * OTA_PROGRESS_PAGE_SIZE
#error "进度数组不能容纳最大固件包"
#endif
#if OTA_PROGRESS_MAX_PAGES + 1U > OTA_PROGRESS_SLOT_COUNT
#error "日志槽必须足够记录所有页面和最终有效状态"
#endif

/* 页头偏移：magic/格式/头长/版本/总长/payload CRC/保留/头 CRC/commit。 */
#define OTA_PROGRESS_MAGIC         0x4A4C5052UL
#define OTA_PROGRESS_SCHEMA        1U
#define OTA_PROGRESS_COMMIT        0xA55A3CC3UL
#define OTA_PROGRESS_PAGE_DONE     1U
#define OTA_PROGRESS_VALID_RECORD  2U

typedef enum {
    OTA_PROGRESS_OK=0,
    OTA_PROGRESS_EMPTY,
    OTA_PROGRESS_BAD_ARGUMENT,
    OTA_PROGRESS_IO_ERROR,
    OTA_PROGRESS_BAD_HEADER,
    OTA_PROGRESS_BAD_RECORD,
    OTA_PROGRESS_BAD_ORDER,
    OTA_PROGRESS_CONFLICT,
    OTA_PROGRESS_FULL,
    OTA_PROGRESS_VERIFY_FAILED
} ota_progress_result_t;

typedef enum {
    OTA_PROGRESS_WRITING=1,
    OTA_PROGRESS_VERIFYING=2,
    OTA_PROGRESS_VALID=3
} ota_progress_state_t;

typedef struct {
    uint32_t firmware_version;
    uint32_t total_size;
    uint32_t payload_crc32;
} ota_progress_image_t;

typedef struct {
    ota_progress_image_t image;
    ota_progress_state_t state;
    uint16_t total_pages;
    uint16_t completed_pages;
    uint16_t next_page;
    uint16_t used_slots; /* 最后一个非空槽之后的位置，包含撕裂槽。 */
    uint32_t completed_bytes; /* 数据量，不是文件开头的连续写入偏移。 */
    uint32_t next_offset;     /* 全部页完成时为 total_size，否则为下一页包偏移。 */
    uint32_t page_crc32[OTA_PROGRESS_MAX_PAGES];
} ota_progress_info_t;

/* 注入 Flash 操作，模块不直接调用 STM32 库。写操作只会落在事务页内。
 * read 还需支持读取 App 区，以核对已提交页面。返回非零表示成功。
 * program_halfword 只能对擦除态半字编程；擦写函数负责解锁、等待、上锁。
 */
typedef struct {
    void *context;
    uint8_t (*read)(void *context,uint32_t address,uint8_t *data,uint32_t length);
    uint8_t (*erase_page)(void *context,uint32_t address);
    uint8_t (*program_halfword)(void *context,uint32_t address,uint16_t value);
} ota_progress_flash_t;

/* 回调必须校验完整包头、payload CRC、目标、向量表，并匹配传入固件身份。
 * 本模块只负责持久化；不能用固定返回成功的回调代替整包验证。
 */
typedef uint8_t (*ota_progress_verify_image_t)(void *context,const ota_progress_image_t *expected);

uint32_t ota_progress_crc32(const uint8_t *data,uint32_t length);
/* begin 会擦除此页；调用方只能在明确开始新事务或整包重传时调用。 */
ota_progress_result_t ota_progress_begin(const ota_progress_flash_t *flash,const ota_progress_image_t *image);
/* load 成功才更新输出；空页、旧格式、损坏均不产生可用进度。 */
ota_progress_result_t ota_progress_load(const ota_progress_flash_t *flash,ota_progress_info_t *info);
/* 调用前须确保该页已可靠写入；本函数先回读 CRC，再提交记录。
 * 页序为 1..末页、0；已完成页以同一 CRC 再提交是幂等操作。
 */
ota_progress_result_t ota_progress_append_page(const ota_progress_flash_t *flash,uint16_t page,uint32_t page_crc32);
/* 恢复后、继续擦写前调用，确认所有已提交页仍与记录一致。 */
ota_progress_result_t ota_progress_check_pages(const ota_progress_flash_t *flash);
/* 所有页完成、页 CRC 与整包验证均通过，才追加 VALID；重复调用不会重复占槽。 */
ota_progress_result_t ota_progress_append_valid(const ota_progress_flash_t *flash,
    ota_progress_verify_image_t verify_image,void *context);

#endif
