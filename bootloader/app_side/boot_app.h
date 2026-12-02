/**
 * @file    boot_app.h
 * @brief   App 侧配合 Bootloader 的接口（参考实现，不参与 Bootloader 编译）。
 *
 * 使用步骤：
 *   1. App 用 bootloader/ld/STM32F103_app_16k.ld 链接到 0x08004000；
 *   2. 在 App 的 main() 最开头调用 BootApp_Init()；
 *   3. 想升级时调用 BootApp_RequestUpgrade()。
 */

#ifndef BOOT_APP_H
#define BOOT_APP_H

#include <stdint.h>

/* App 必须链接到 0x08004000（16 KB Bootloader 之后）。
 * 对应链接脚本：bootloader/ld/STM32F103_app_16k.ld */
#define BOOT_APP_BASE  0x08004000u

/**
 * @brief 把中断向量表搬到 App 自己的 0x08004000。
 *
 * 在 main() 最开头、HAL_Init() 之前调用。
 * 如果 App 一定从 Bootloader 跳入，Bootloader 已经设过 VTOR；
 * 这里再设一次是为了兼容“调试器直接运行 App”的场景。
 */
void BootApp_Init(void);

/**
 * @brief 请求升级：写 BKP_DR1=0xB007 + 软复位。
 *
 * Bootloader 启动时读到这个标志，就不自动跳 App，
 * 停在升级模式等上位机发固件。
 */
void BootApp_RequestUpgrade(void);

#endif /* BOOT_APP_H */
