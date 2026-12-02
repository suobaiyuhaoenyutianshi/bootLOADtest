/**
 * @file    boot_core.h
 * @brief   升级状态机与跳转接口（与 UART/CAN 无关）。
 *
 * 状态机概览：
 *
 *   WAIT --START--> RECV --DATA...--> END --> DONE --> 跳 App
 *     |               |
 *     |               +--断流 5 s / ABORT / Flash 错--> WAIT
 *     |
 *     +--3 s 内无 START，且 App/Meta 合法--> 跳 App
 *
 * BootCore_Init() 负责上电决策；
 * BootCore_Task() 在主循环里被反复调用，必须非阻塞。
 */

#ifndef BOOT_CORE_H
#define BOOT_CORE_H

#include "boot.h"
#include "boot_port.h"
#include "boot_flash.h"

/**
 * @brief 上电初始化：读 Meta、读 BKP 请求、决定是否允许自动跳 App。
 *
 * 决策结果放在内部 s_can_jump：
 *   1 = 3 秒内没有 START 就跳 App；
 *   0 = 停在 Boot 等升级（Meta 不可信 / App 向量非法 / App 请求升级）。
 */
void BootCore_Init(void);

/**
 * @brief 主循环任务：取帧、分发、处理超时和 LED。
 *
 * 必须非阻塞：Poll() 没有帧就立刻返回。
 */
void BootCore_Task(void);

/**
 * @brief 检查 0x08004000 处的 App 向量表是否合法。
 *
 * 检查项：
 *   - 初始 MSP 在 RAM 范围且 4 字节对齐；
 *   - Reset_Handler 在 App 区；
 *   - Reset_Handler 的 bit0=1（Thumb）。
 *
 * @return 1=合法，0=非法
 */
int  BootJump_IsAppValid(void);

/**
 * @brief 跳转到 App。
 *
 * 会关中断、清 NVIC、停 SysTick、HAL_DeInit、设 VTOR/MSP，
 * 最后跳到 App 的 Reset_Handler；正常情况下不返回。
 *
 * 调用前应先确认 BootJump_IsAppValid() == 1。
 */
void BootJump_ToApp(void);

#endif /* BOOT_CORE_H */
