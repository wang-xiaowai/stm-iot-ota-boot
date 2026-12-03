#include "boot_ota_log.h"
#include "usart.h"

#if BOOT_OTA_LOG_ENABLE
static uint8_t log_enabled=0U;

/* 不依赖升级通道的 SysTick 超时；串口异常时关闭日志，继续执行升级逻辑。 */
static uint8_t log_wait(uint16_t flag)
{
    uint32_t remaining=100000U;
    while(log_enabled && remaining--!=0U)
        if(USART_GetFlagStatus(update_usart.usart,flag)!=RESET)
            return 1U;
    log_enabled=0U;
    return 0U;
}

static void log_byte(uint8_t value)
{
    if(log_wait(USART_FLAG_TXE))
        USART_SendData(update_usart.usart,value);
}

static void log_text(const char *text)
{
    while(log_enabled && *text!='\0')
        log_byte((uint8_t)*text++);
}

static void log_number(uint32_t value)
{
    char digits[10];
    uint8_t count=0U;
    do {
        digits[count++]=(char)('0'+value%10U);
        value/=10U;
    } while(value!=0U);
    while(count!=0U)
        log_byte((uint8_t)digits[--count]);
}

static void log_end_line(void)
{
    log_text("\r\n");
    /* 确认停止位也发完，才能进入 IAP 或跳转 App。 */
    (void)log_wait(USART_FLAG_TC);
}

void boot_ota_log_begin(void)
{
    usart_init(&update_usart);
    usart_receive_interrupt_enable(&update_usart,DISABLE);
    log_enabled=1U;
    log_text("[OTA] C3升级日志\r\n");
    (void)log_wait(USART_FLAG_TC);
}

void boot_ota_log_event(const char *event,uint32_t value)
{
    log_text("[OTA] ");log_text(event);log_text("=");log_number(value);
    log_end_line();
}

void boot_ota_log_progress(const char *event,const ota_progress_info_t *progress)
{
    log_text("[OTA] ");log_text(event);
    log_text(" 版本=");log_number(progress->image.firmware_version);
    log_text(" 已提交=");log_number(progress->completed_pages);
    log_text("/");log_number(progress->total_pages);
    log_text(" 下一页=");
    if(progress->next_page==OTA_PROGRESS_NO_PAGE)
        log_text("无");
    else
        log_number(progress->next_page);
    log_text(" 偏移=");log_number(progress->next_offset);
    log_end_line();
}

void boot_ota_log_page(uint16_t page,const ota_progress_info_t *progress)
{
    log_text("[OTA] 页已提交 页=");log_number(page);
    log_text(" 进度=");log_number(progress->completed_pages);
    log_text("/");log_number(progress->total_pages);
    log_end_line();
}

void boot_ota_log_stop(void)
{
    log_enabled=0U;
}
#endif
