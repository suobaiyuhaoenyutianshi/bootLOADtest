/*
 * keyTask.h —— 按键任务层接口
 *
 * 【文件作用】声明按键扫描/消费者任务与初始化入口，并统一定义慢任务栈深度。
 * 【所属层次】应用层输入模块（app/key）。
 * 【调用关系】main.c 在调度器启动前调用 VkeyTotalInit() 建队列并初始化按键，
 *             随后创建扫描/消费者任务；BmCore 或 vKeyScanTask 周期调用 vKeyScanStep()。
 */
/* 说明：VkeyTotalInit 的实际职责是"初始化六路按键并创建公共队列 xKeysQue"，
 * 消费者任务由 main.c 创建；下面的旧注释保持原样，避免改动代码行。 */
#ifndef TASK_KEYS_KEYTOYAOL_H
#define  TASK_KEYS_KEYTOYAOL_H
#include "key.h"
#include "KEY1.h"
/* 慢按键任务（KEYSLOW）的栈深度，单位：字。
 * 创建任务与内存监控注册共用这一个宏，避免两处数字不一致。 */
#define TASK_STACK_KEY_SLOW     128
void vKeyWorkerTask(void *pvArg);//消费者任务 队列
void vKeyScanTask(void *pvArg);//扫描任务：每 10 ms 调一次 vKeyScanStep
void vKeySlowTask(void *pvArg);//慢回调消费者：KEYU/KEYD 共用的唯一执行者
void VkeyTotalInit(void* pvArg);//是检测任务循环前的调用每个键的初始化  与创建消费者任务 队列QueueHandle_t xKeysQue 这个创建的大小是job_t 10个先
void vKeyScanStep(void);//单次扫描，由 BmCore 的 10 ms 分频调用
#endif