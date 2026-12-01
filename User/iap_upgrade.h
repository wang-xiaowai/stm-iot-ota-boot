#ifndef IAP_UPGRADE_H_
#define IAP_UPGRADE_H_

/* 初始化本地救援口并等待 PC 的 START、DATA、END；不查询 ESP、不调用 C3 升级。 */
void iap_upgrade_run(void);

#endif
