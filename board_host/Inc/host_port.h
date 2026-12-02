/**
 * @file    host_port.h
 * @brief   C8T6 板卡上位机的 UART 传输层接口。
 *
 * 两个物理口：
 *   USART1 PA9/PA10  -> 目标板 RCT6（下游）
 *   USART2 PA2/PA3   -> PC / 镜像源（上游）
 *
 * 两层都使用同一套 HostFrame 协议，所以状态机不需要知道
 * 数据是从哪个串口来的。
 *
 * 角色与调用关系：
 *   PC → USART2(PA2/PA3) → C8T6 → USART1(PA9/PA10) → RCT6。
 *   port_uart.c 实现本文件的接口；host_core.c 只调用本文件，
 *   不直接访问 HAL/UART 寄存器，便于在 PC 上替换成 fake 端口做状态机测试。
 *
 * 线程/中断约定：
 *   - 所有 Poll/Send 接口都只能在主循环调用，不能在 ISR 里调用；
 *   - 中断与主循环之间只通过 port_uart.c 的环形缓冲交接字节，
 *     本文件不暴露任何 ISR 上下文函数。
 */

#ifndef HOST_PORT_H
#define HOST_PORT_H

#include "host.h"

/* 初始化双 UART（115200 8N1）、GPIO、NVIC 与首个中断接收；主循环前调用一次。
 * @note 内部会调用阻塞式 HAL_UART_Init，失败进入 Error_Handler()。 */
void HostPort_Init(void);

/* 毫秒时基；实际实现返回 HAL_GetTick()。
 * 单独抽出来是为了让 host_core.c 不依赖 HAL，方便在 PC 上做状态机测试。
 * @return 自启动以来的毫秒数（32 位，约 49.7 天回绕一次）
 * @note 非阻塞；可在主循环调用，也可在 ISR 中读取（只读 SysTick 计数）。 */
uint32_t HostPort_GetTick(void);

/* 非阻塞取一帧：1=取到，0=暂时没有 */
/* 从上游（USART2/PC）环形缓冲取并解析一帧。
 * @param frame 输出：解析成功时写入完整帧
 * @retval 1 取到完整且 CRC 正确的帧；0 暂无完整帧
 * @note 非阻塞；只允许在主循环调用。 */
int HostPort_PollUp(HostFrame *frame);
/* 从下游（USART1/RCT6）环形缓冲取并解析一帧，语义同 HostPort_PollUp。 */
int HostPort_PollDown(HostFrame *frame);

/* 发送一帧；内部阻塞发送，但只发一帧（约 23 ms @115200） */
/* @param frame 待发送帧（cmd/len/payload）
 * @note 阻塞式 HAL_UART_Transmit，超时 1000 ms；只能在主循环调用，
 *       不可在 ISR 中调用。发送失败不会重试，由上层超时机制兜底。 */
void HostPort_SendUp(const HostFrame *frame);
/* 向下游（USART1/RCT6）发送一帧；阻塞语义与 HostPort_SendUp 相同。
 * @param frame 待发送帧
 * @note 只能在主循环调用，不可在 ISR 中调用。 */
void HostPort_SendDown(const HostFrame *frame);

#endif /* HOST_PORT_H */
