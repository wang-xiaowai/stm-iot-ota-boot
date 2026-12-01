#ifndef BOOT_IMAGE_H_
#define BOOT_IMAGE_H_

#include "stm32f10x.h"

/* 公共镜像访问与校验，不依赖 C3 或 IAP 的会话状态。 */
uint32_t flash_read_le32(uint32_t address);
uint8_t app_image_is_valid(void);
void jump_to_app(void);

#endif
