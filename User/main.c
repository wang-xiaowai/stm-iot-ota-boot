#include "stm32f10x.h"
#include "flash.h"
#include "boot_image.h"
#include "boot_diagnostics.h"
#include "boot_ota_log.h"
#include "c3_upgrade.h"
#include "iap_upgrade.h"
#include "ota_transaction.h"
#include "ota_progress_stm32.h"

/* 按页头格式分流读取；损坏元数据也留在升级路径，不把它当成已完成。 */
static uint8_t boot_has_unfinished_upgrade(void)
{
	ota_progress_info_t progress;
	ota_transaction_info_t transaction;
	uint32_t magic=flash_read_le32(OTA_TRANSACTION_ADDR);
	uint32_t offset;
	if(magic==OTA_PROGRESS_MAGIC)
		return ota_progress_load(&ota_progress_stm32,&progress)!=OTA_PROGRESS_OK
			|| progress.state!=OTA_PROGRESS_VALID;
	if(ota_transaction_load_latest(&transaction))
		return ota_transaction_is_unfinished(&transaction);
	/* 全空页允许正常启动；包含中断写入或未知内容时走救援。 */
	for(offset=0U;offset<PAGE_SIZE;offset+=4U)
		if(flash_read_le32(OTA_TRANSACTION_ADDR+offset)!=0xFFFFFFFFUL)
			return 1U;
	return 0U;
}

/* 只做启动分流：升级请求或未完成事务先尝试 C3，失败后进入 IAP。 */
static uint8_t boot_prepare_app(void)
{
	uint8_t unfinished;

	unfinished=boot_has_unfinished_upgrade();
	if(*(const volatile uint32_t *)OTA_REQUEST_ADDR==OTA_FLAG_MAGIC || unfinished)
	{
		if(!c3_upgrade_run())
		{
			boot_ota_log_event("C3失败，等待IAP",1U);
			boot_ota_log_stop();
			return 0U;
		}
		/* 仅在 C3 确认镜像就绪后清请求；失败时保留请求供 IAP 接管。 */
		if(!flash_clear_flag(OTA_REQUEST_ADDR))
		{
			boot_ota_log_event("请求清除失败，等待IAP",1U);
			boot_ota_log_stop();
			return 0U;
		}
		boot_ota_log_event("请求已清除，准备启动App",0U);
		boot_ota_log_stop();
		return 1U;
	}
	return app_image_is_valid();
}

int main(void)
{
	boot_diagnostics_run();
	if(boot_prepare_app())
		jump_to_app();
	/* C3 无缓存、失败或 App 无效时等待本地救援，不自动返回旧 App。 */
	iap_upgrade_run();
	while(1)
	{
	}
}
