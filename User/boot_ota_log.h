#ifndef BOOT_OTA_LOG_H_
#define BOOT_OTA_LOG_H_

#include "ota_progress.h"

/* C3 阶段使用 USART1 输出 UTF-8 日志；关闭后不占用发送通道。 */
#ifndef BOOT_OTA_LOG_ENABLE
#define BOOT_OTA_LOG_ENABLE 1U
#endif

#if BOOT_OTA_LOG_ENABLE
void boot_ota_log_begin(void);
void boot_ota_log_event(const char *event,uint32_t value);
void boot_ota_log_progress(const char *event,const ota_progress_info_t *progress);
void boot_ota_log_page(uint16_t page,const ota_progress_info_t *progress);
void boot_ota_log_stop(void);
#else
#define boot_ota_log_begin() ((void)0)
#define boot_ota_log_event(event,value) ((void)0)
#define boot_ota_log_progress(event,progress) ((void)0)
#define boot_ota_log_page(page,progress) ((void)0)
#define boot_ota_log_stop() ((void)0)
#endif

#endif
