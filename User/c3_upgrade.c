#include "c3_upgrade.h"
#include "boot_image.h"
#include "boot_diagnostics.h"
#include "flash.h"
#include "ota_transaction.h"
#include "ota_progress_stm32.h"
#include "ota_transport.h"
#include "ota_transport_protocol.h"

/* 同时检查实际固件完整性与本次事务身份，供最终 VALID 提交使用。 */
static uint8_t c3_verify_image(void *context,const ota_progress_image_t *image)
{
    (void)context;
    return app_image_is_valid()
        && flash_read_le32(APP_HEADER_ADDR+OTA_IMAGE_FW_VERSION_OFFSET)==image->firmware_version
        && flash_read_le32(APP_HEADER_ADDR+OTA_IMAGE_PAYLOAD_SIZE_OFFSET)+OTA_IMAGE_HEADER_SIZE==image->total_size
        && flash_read_le32(APP_HEADER_ADDR+OTA_IMAGE_PAYLOAD_CRC32_OFFSET)==image->payload_crc32;
}

static uint8_t c3_query_info_with_retry(ota_transport_info_t *info)
{
    uint8_t attempt;
    for(attempt=0U;attempt<STMOTA_REQUEST_MAX_RETRY;attempt++)
        if(ota_transport_get_info(&c3_transport_usart,info)==OTA_TRANSPORT_OK)
            return 1U;
    return 0U;
}

static uint8_t c3_same_image(const ota_progress_image_t *image,const ota_transport_info_t *cache)
{
    return image->firmware_version==cache->firmware_version
        && image->total_size==cache->total_size && image->payload_crc32==cache->payload_crc32;
}

/* 一页完全读入 RAM 后才擦写 App；末页只计算包内有效字节的 CRC。 */
static uint8_t c3_download_page(const ota_transport_info_t *cache,uint16_t page,uint32_t *request_id)
{
    static uint8_t page_data[PAGE_SIZE];
    uint32_t page_offset=(uint32_t)page*PAGE_SIZE;
    uint32_t page_length=cache->total_size-page_offset;
    uint32_t received=0U,expected_crc;
    uint16_t chunk_size=cache->chunk_size,length;
    uint8_t attempt;
    ota_transport_result_t result;

    if(page_length>PAGE_SIZE)
        page_length=PAGE_SIZE;
    while(received<page_length)
    {
        length=(uint16_t)(page_length-received);
        if(length>chunk_size)
            length=chunk_size;
        result=OTA_TRANSPORT_TIMEOUT;
        for(attempt=0U;attempt<STMOTA_REQUEST_MAX_RETRY;attempt++)
        {
            result=ota_transport_read_block(&c3_transport_usart,*request_id,
                page_offset+received,length,page_data+received);
            if(result==OTA_TRANSPORT_OK)
                break;
        }
        if(result!=OTA_TRANSPORT_OK)
            return 0U;
        received+=length;
        (*request_id)++;
    }
    expected_crc=ota_progress_crc32(page_data,page_length);
    if(!flash_write_data(APP_HEADER_ADDR+page_offset,page_data,page_length))
        return 0U;
    /* 此处复位会重写整页，不会把尚未提交的页算入进度。 */
    if(page==1U)
        ota_test_failpoint(BOOT_OTA_FAILPOINT_MID_WRITE);
    return ota_progress_append_page(&ota_progress_stm32,page,expected_crc)==OTA_PROGRESS_OK;
}

/* 每次成功提交一页后重新加载进度，统一处理第 0 页最后写和掉电续传。 */
static uint8_t c3_download_image(const ota_transport_info_t *cache)
{
    ota_progress_info_t progress;
    uint32_t request_id=0U;
    flash_write_begin();
    while(1)
    {
        if(ota_progress_load(&ota_progress_stm32,&progress)!=OTA_PROGRESS_OK)
            return 0U;
        if(progress.next_page==OTA_PROGRESS_NO_PAGE)
            return 1U;
        if(!c3_download_page(cache,progress.next_page,&request_id))
            return 0U;
    }
}

/* C3 只从 ESP 拉取；无缓存或恢复失败交给主函数转入 IAP。 */
uint8_t c3_upgrade_run(void)
{
    ota_transport_info_t cache;
    ota_progress_info_t progress;
    ota_progress_image_t image;
    ota_transaction_info_t legacy;
    ota_progress_result_t progress_result,check_result;
    uint8_t resume=0U;

    if(!ota_transport_begin(&c3_transport_usart) || !c3_query_info_with_retry(&cache))
        return 0U;
    if(cache.total_size<OTA_IMAGE_HEADER_SIZE+8U || cache.total_size>OTA_IMAGE_MAX_TOTAL_SIZE
        || cache.chunk_size==0U || cache.chunk_size>STMOTA_MAX_CHUNK_SIZE)
        return 0U;
    image.firmware_version=cache.firmware_version;
    image.total_size=cache.total_size;
    image.payload_crc32=cache.payload_crc32;
    progress_result=ota_progress_load(&ota_progress_stm32,&progress);
    if(progress_result==OTA_PROGRESS_OK)
    {
        if(progress.state!=OTA_PROGRESS_VALID)
        {
            /* 未完成事务只能使用同一份缓存，不按版本号猜测是否同一包。 */
            if(!c3_same_image(&progress.image,&cache))
                return 0U;
            check_result=ota_progress_check_pages(&ota_progress_stm32);
            if(check_result==OTA_PROGRESS_OK)
                resume=progress.used_slots<OTA_PROGRESS_SLOT_COUNT;
            else if(check_result!=OTA_PROGRESS_VERIFY_FAILED)
                return 0U;
            /* 已提交页损坏或槽耗尽：同一身份下显式重建，重新下载整包。 */
        }
        else if(c3_same_image(&progress.image,&cache) && c3_verify_image(0,&image))
            return 1U;
        else if(app_image_is_valid() && cache.firmware_version<=flash_read_le32(
            APP_HEADER_ADDR+OTA_IMAGE_FW_VERSION_OFFSET))
            return 0U;
    }
    else if(progress_result==OTA_PROGRESS_EMPTY || progress_result==OTA_PROGRESS_BAD_HEADER)
    {
        /* 旧格式只用于迁移和识别 IAP 所有权，不能伪装成按页续传。 */
        uint8_t has_legacy=ota_transaction_load_latest(&legacy);
        if(has_legacy && legacy.state==OTA_TRANSACTION_STATE_VALID
            && legacy.firmware_version==cache.firmware_version && legacy.total_size==cache.total_size
            && legacy.payload_crc32==cache.payload_crc32 && c3_verify_image(0,&image))
            return 1U;
        if(has_legacy && ota_transaction_is_unfinished(&legacy))
        {
            if(legacy.firmware_version!=cache.firmware_version || legacy.total_size!=cache.total_size
                || legacy.payload_crc32!=cache.payload_crc32)
                return 0U;
        }
        else if(app_image_is_valid() && cache.firmware_version<=flash_read_le32(
            APP_HEADER_ADDR+OTA_IMAGE_FW_VERSION_OFFSET))
            return 0U;
    }
    else
        return 0U;

    if(!resume && ota_progress_begin(&ota_progress_stm32,&image)!=OTA_PROGRESS_OK)
        return 0U;
    ota_test_failpoint(BOOT_OTA_FAILPOINT_WRITING_COMMITTED);
    if(!c3_download_image(&cache))
        return 0U;
    ota_test_failpoint(BOOT_OTA_FAILPOINT_VERIFYING_COMMITTED);
    return ota_progress_append_valid(&ota_progress_stm32,c3_verify_image,0)==OTA_PROGRESS_OK;
}
