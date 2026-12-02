/*
 * bmcore.h —— 域 A（确定性核心）对外接口
 *
 * 【文件作用】声明 1ms 核心步进函数，以及 RTOS 宿主下的初始化/句柄获取接口。
 * 【所属层次】核心层（app/Core），RTOS 宿主与裸机宿主共用。
 * 【调用关系】main.c 在 RTOS 构建里调用 vBmCoreInit()；裸机 main 循环直接调
 *             vBmCoreTick()。监控模块通过 xBmCoreGetTaskHandle() 取句柄。
 */
#ifndef BMCORE_H
#define BMCORE_H

#include "FreeRTOS.h"
#include "task.h"

// BmCore 任务栈：256 word = 1024 B，够 10 Hz DMM 浮点计算
// 单位是"字"（4 字节）；256 字 = 1024 字节。该宏同时用于创建任务和内存监控注册。
#define BMCORE_TASK_STACK_WORDS 256

/**
  * @brief  域 A 的 1ms 核心步进，RTOS 任务和裸机 main 循环共用同一套核心。
  * @param  无
  * @retval 无
  * @note   非阻塞；内部每 10 次调用执行一轮按键扫描与 DMM 处理。
  */
void vBmCoreTick(void); // 1 ms 调一次；RTOS 任务和裸机 main 循环共用同一套核心
#ifndef BM_BAREMETAL
/**
  * @brief  创建 BmCore 任务（仅 RTOS 构建）。
  * @param  无
  * @retval 无
  * @note   必须在 vTaskStartScheduler() 之前调用。
  */
void vBmCoreInit(void);
/**
  * @brief  获取 BmCore 任务句柄。
  * @param  无
  * @retval 任务句柄；未创建时为 NULL
  */
TaskHandle_t xBmCoreGetTaskHandle(void);
#endif

#endif
