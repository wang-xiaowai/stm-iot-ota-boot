#include "c3_upgrade.h"
#include "boot_image.h"
#include "boot_diagnostics.h"
#include "boot_ota_log.h"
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

static void c3_report_info_result(ota_transport_result_t result)
{
    if(result==OTA_TRANSPORT_BUSY)
        boot_ota_log_event("ESP忙，等待旧AT命令结束",(uint32_t)result);
    else
        boot_ota_log_event("缓存查询失败，传输错误",(uint32_t)result);
}

static uint8_t c3_query_info_with_retry(ota_transport_info_t *info)
{
    return ota_transport_get_info_ready(&c3_transport_usart,info,c3_report_info_result)==OTA_TRANSPORT_OK;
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
    ota_progress_result_t progress_result;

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
        {
            boot_ota_log_event("读取失败，包偏移",page_offset+received);
            boot_ota_log_event("传输错误",(uint32_t)result);
            return 0U;
        }
        received+=length;
        (*request_id)++;
    }
    expected_crc=ota_progress_crc32(page_data,page_length);
    if(!flash_write_data(APP_HEADER_ADDR+page_offset,page_data,page_length))
    {
        boot_ota_log_event("App页写入失败，页号",page);
        return 0U;
    }
    /* 此处复位会重写整页，不会把尚未提交的页算入进度。 */
    if(page==1U)
        ota_test_failpoint(BOOT_OTA_FAILPOINT_MID_WRITE);
    progress_result=ota_progress_append_page(&ota_progress_stm32,page,expected_crc);
    if(progress_result!=OTA_PROGRESS_OK)
        boot_ota_log_event("页面进度提交失败，进度错误",(uint32_t)progress_result);
    return progress_result==OTA_PROGRESS_OK;
}

/* 每次成功提交一页后重新加载进度，统一处理第 0 页最后写和掉电续传。 */
static uint8_t c3_download_image(const ota_transport_info_t *cache)
{
    ota_progress_info_t progress;
    uint32_t request_id=0U;
    uint16_t page;
    flash_write_begin();
    while(1)
    {
        if(ota_progress_load(&ota_progress_stm32,&progress)!=OTA_PROGRESS_OK)
        {
            boot_ota_log_event("进度重读失败",1U);
            return 0U;
        }
        if(progress.next_page==OTA_PROGRESS_NO_PAGE)
            return 1U;
        page=progress.next_page;
        boot_ota_log_progress("准备下载",&progress);
        if(!c3_download_page(cache,page,&request_id))
            return 0U;
        /* 只有提交成功且重新从 Flash 解码通过，才打印完成进度。 */
        if(ota_progress_load(&ota_progress_stm32,&progress)!=OTA_PROGRESS_OK)
            return 0U;
        boot_ota_log_page(page,&progress);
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

    boot_ota_log_begin();
    if(!ota_transport_begin(&c3_transport_usart))
    {
        boot_ota_log_event("C3通道初始化失败",1U);
        return 0U;
    }
    if(!c3_query_info_with_retry(&cache))
        return 0U;
    if(cache.total_size<OTA_IMAGE_HEADER_SIZE+8U || cache.total_size>OTA_IMAGE_MAX_TOTAL_SIZE
        || cache.chunk_size==0U || cache.chunk_size>STMOTA_MAX_CHUNK_SIZE)
    {
        boot_ota_log_event("缓存参数非法",1U);
        return 0U;
    }
    boot_ota_log_event("缓存版本",cache.firmware_version);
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
            {
                boot_ota_log_event("缓存与未完成事务不匹配",1U);
                return 0U;
            }
            check_result=ota_progress_check_pages(&ota_progress_stm32);
            if(check_result==OTA_PROGRESS_OK)
            {
                resume=progress.used_slots<OTA_PROGRESS_SLOT_COUNT;
                if(resume)
                    boot_ota_log_progress("恢复事务，已提交页CRC通过",&progress);
                else
                    boot_ota_log_event("日志槽耗尽，整包重传",1U);
            }
            else if(check_result!=OTA_PROGRESS_VERIFY_FAILED)
            {
                boot_ota_log_event("已提交页检查失败，进度错误",(uint32_t)check_result);
                return 0U;
            }
            else
                boot_ota_log_event("已提交页CRC不匹配，整包重传",1U);
            /* 已提交页损坏或槽耗尽：同一身份下显式重建，重新下载整包。 */
        }
        else if(c3_same_image(&progress.image,&cache) && c3_verify_image(0,&image))
        {
            boot_ota_log_event("已有VALID与镜像匹配，版本",cache.firmware_version);
            return 1U;
        }
        else if(app_image_is_valid() && cache.firmware_version<=flash_read_le32(
            APP_HEADER_ADDR+OTA_IMAGE_FW_VERSION_OFFSET))
        {
            boot_ota_log_event("拒绝同版本或降级，缓存版本",cache.firmware_version);
            return 0U;
        }
    }
    else if(progress_result==OTA_PROGRESS_EMPTY || progress_result==OTA_PROGRESS_BAD_HEADER)
    {
        /* 旧格式只用于迁移和识别 IAP 所有权，不能伪装成按页续传。 */
        uint8_t has_legacy=ota_transaction_load_latest(&legacy);
        if(has_legacy && legacy.state==OTA_TRANSACTION_STATE_VALID
            && legacy.firmware_version==cache.firmware_version && legacy.total_size==cache.total_size
            && legacy.payload_crc32==cache.payload_crc32 && c3_verify_image(0,&image))
        {
            boot_ota_log_event("旧VALID与镜像匹配，版本",cache.firmware_version);
            return 1U;
        }
        if(has_legacy && ota_transaction_is_unfinished(&legacy))
        {
            if(legacy.firmware_version!=cache.firmware_version || legacy.total_size!=cache.total_size
                || legacy.payload_crc32!=cache.payload_crc32)
            {
                boot_ota_log_event("旧事务摘要不匹配",1U);
                return 0U;
            }
            boot_ota_log_event("迁移旧事务，整包重传",1U);
        }
        else if(app_image_is_valid() && cache.firmware_version<=flash_read_le32(
            APP_HEADER_ADDR+OTA_IMAGE_FW_VERSION_OFFSET))
        {
            boot_ota_log_event("拒绝同版本或降级，缓存版本",cache.firmware_version);
            return 0U;
        }
    }
    else
    {
        boot_ota_log_event("事务加载失败，进度错误",(uint32_t)progress_result);
        return 0U;
    }

    if(!resume)
    {
        progress_result=ota_progress_begin(&ota_progress_stm32,&image);
        if(progress_result!=OTA_PROGRESS_OK)
        {
            boot_ota_log_event("事务建立失败，进度错误",(uint32_t)progress_result);
            return 0U;
        }
        boot_ota_log_event("新建事务，版本",image.firmware_version);
    }
    ota_test_failpoint(BOOT_OTA_FAILPOINT_WRITING_COMMITTED);
    if(!c3_download_image(&cache))
        return 0U;
    ota_test_failpoint(BOOT_OTA_FAILPOINT_VERIFYING_COMMITTED);
    boot_ota_log_event("页面全部完成，开始整包校验",image.firmware_version);
    progress_result=ota_progress_append_valid(&ota_progress_stm32,c3_verify_image,0);
    if(progress_result!=OTA_PROGRESS_OK)
        boot_ota_log_event("整包校验或VALID提交失败，进度错误",(uint32_t)progress_result);
    else
        boot_ota_log_event("VALID已提交，版本",image.firmware_version);
    return progress_result==OTA_PROGRESS_OK;
}
