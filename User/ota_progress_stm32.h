#ifndef OTA_PROGRESS_STM32_H_
#define OTA_PROGRESS_STM32_H_

#include "ota_progress.h"

/* C3 进度页的 STM32 Flash 适配；IAP START 接管后会重建旧格式事务。 */
extern const ota_progress_flash_t ota_progress_stm32;

#endif
