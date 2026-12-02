/**
 * @file    boot_app.c
 * @brief   App 侧配合 Bootloader 的两个小函数（不属于 Bootloader 固件）。
 *
 * 这个文件放在 bootloader/app_side/，是给主 App 工程参考/复制用的：
 *   1. BootApp_Init()          -> 把中断向量表搬到 0x08004000；
 *   2. BootApp_RequestUpgrade()-> 写 BKP 标志并复位，进入升级模式。
 *
 * 如果 App 只通过 Bootloader 跳入，Bootloader 在跳转前已经设好 VTOR；
 * BootApp_Init() 主要用于“调试器直接把 PC 指到 App”或 App 自己改过 VTOR 的情况。
 * 建议保留，成本只有一条寄存器写。
 *
 * 逻辑主线：
 *   BootApp_Init() 解决“App 被调试器直接运行/VTOR 被改”时中断仍进 Boot
 *   向量表的问题；BootApp_RequestUpgrade() 则通过 BKP_DR1 给下一次上电的
 *   Boot 留“请停在升级模式”的信箱。
 */

#include "boot_app.h"

#include "stm32f1xx_hal.h"

/* F103 的 BKP 数据寄存器只有 16 位，所以魔术字也用 16 位 */
#define BOOT_BKP_MAGIC  0xB007u

/**
 * @brief 把中断向量表基地址设到 App 的 0x08004000。
 *
 * Cortex-M 复位后 VTOR 默认指向 0x08000000（Bootloader 的向量表）。
 * 如果 App 被调试器直接运行，或者 App 自己改过 VTOR，
 * 中断会跳到 Bootloader 的 handler，表现为“一进中断就死”。
 *
 * 调用时机：main() 最开头、HAL_Init() 之前。
 * 必须在任何中断使能之前完成。
 *
 * @param 无
 * @retval 无
 * @note 只写 VTOR + DSB/ISB，无阻塞；不能等中断使能之后再调用，
 *       也不能在中断里调用（会打断正在使用旧向量表的中断）。
 */
void BootApp_Init(void)
{
    SCB->VTOR = BOOT_APP_BASE;
    __DSB();  /* 确保 VTOR 写入完成 */
    __ISB();  /* 清流水线，后续取指使用新向量表 */
}

/**
 * @brief 请求进入 Bootloader 升级模式。
 *
 * 做法：
 *   1. 打开 PWR/BKP 时钟，允许访问备份域；
 *   2. BKP_DR1 写入 0xB007；
 *   3. 软复位。
 *
 * Bootloader 启动时读到 BKP_DR1 == 0xB007，就把 s_force_wait 置 1，
 * 不自动跳 App，停在升级模式等上位机。
 *
 * 注意：BKP 域如果没有 VBAT 电池，掉电后会丢失；
 *       但这里写完立即复位，复位过程中 BKP 仍由 VDD 供电，足够用。
 *
 * @param 无
 * @retval 无（NVIC_SystemReset() 后不再返回）
 * @note 会开 PWR/BKP 时钟并立即软复位；只能在主循环上下文调用，
 *       不能在中断里调用（否则复位会打断中断上下文）。
 */
void BootApp_RequestUpgrade(void)
{
    __HAL_RCC_PWR_CLK_ENABLE();
    __HAL_RCC_BKP_CLK_ENABLE();
    HAL_PWR_EnableBkUpAccess();

    /* F103 的 BKP 数据寄存器是 16 位 */
    BKP->DR1 = BOOT_BKP_MAGIC;
    __DSB();

    NVIC_SystemReset();
}
