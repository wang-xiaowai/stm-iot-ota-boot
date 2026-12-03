#include "ota_progress_stm32.h"
#include "flash.h"

#if OTA_PROGRESS_ADDR != OTA_TRANSACTION_ADDR || OTA_PROGRESS_APP_ADDR != APP_HEADER_ADDR \
    || OTA_PROGRESS_PAGE_SIZE != PAGE_SIZE || OTA_PROGRESS_SIZE != PAGE_SIZE
#error "升级进度布局必须与实际 Flash 分区一致"
#endif

static uint8_t progress_read(void *context,uint32_t address,uint8_t *data,uint32_t length)
{
    uint32_t index;
    (void)context;
    if(data==0 || address<OTA_PROGRESS_ADDR || address>=APP_ADDR_END
        || length>APP_ADDR_END-address)
        return 0U;
    for(index=0U;index<length;index++)
        data[index]=*(const volatile uint8_t *)(address+index);
    return 1U;
}

static uint8_t progress_erase(void *context,uint32_t address)
{
    FLASH_Status status;
    (void)context;
    if(address!=OTA_PROGRESS_ADDR)
        return 0U;
    FLASH_Unlock();
    FLASH_ClearFlag(FLASH_FLAG_EOP | FLASH_FLAG_PGERR | FLASH_FLAG_WRPRTERR);
    status=FLASH_ErasePage(address);
    FLASH_Lock();
    return status==FLASH_COMPLETE;
}

static uint8_t progress_program(void *context,uint32_t address,uint16_t value)
{
    FLASH_Status status;
    (void)context;
    if(address<OTA_PROGRESS_ADDR || address>=OTA_PROGRESS_ADDR+OTA_PROGRESS_SIZE
        || (address&1U)!=0U || *(const volatile uint16_t *)address!=0xFFFFU)
        return 0U;
    FLASH_Unlock();
    FLASH_ClearFlag(FLASH_FLAG_EOP | FLASH_FLAG_PGERR | FLASH_FLAG_WRPRTERR);
    status=FLASH_ProgramHalfWord(address,value);
    FLASH_Lock();
    return status==FLASH_COMPLETE;
}

const ota_progress_flash_t ota_progress_stm32={0,progress_read,progress_erase,progress_program};
