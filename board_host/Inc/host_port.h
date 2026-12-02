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
 */

#ifndef HOST_PORT_H
#define HOST_PORT_H

#include "host.h"

void HostPort_Init(void);

/* 毫秒时基；实际实现返回 HAL_GetTick()。
 * 单独抽出来是为了让 host_core.c 不依赖 HAL，方便在 PC 上做状态机测试。 */
uint32_t HostPort_GetTick(void);

/* 非阻塞取一帧：1=取到，0=暂时没有 */
int HostPort_PollUp(HostFrame *frame);
int HostPort_PollDown(HostFrame *frame);

/* 发送一帧；内部阻塞发送，但只发一帧（约 23 ms @115200） */
void HostPort_SendUp(const HostFrame *frame);
void HostPort_SendDown(const HostFrame *frame);

#endif /* HOST_PORT_H */
