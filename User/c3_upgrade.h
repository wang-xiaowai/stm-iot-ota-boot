#ifndef C3_UPGRADE_H_
#define C3_UPGRADE_H_

#include "stm32f10x.h"

/* 只从 ESP 拉取及验证固件。成功返回 1；失败返回 0，不清请求、不跳 App、不调用 IAP。 */
uint8_t c3_upgrade_run(void);

#endif
