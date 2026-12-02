/*
 * bmcore.c —— 域 A（确定性核心）的 1ms 节拍实现
 *
 * 【文件作用】把与硬件/RTOS 无关的核心逻辑（按键扫描、DMM 换算）收拢到一个函数
 *             vBmCoreTick() 里，RTOS 宿主和裸机宿主都能复用同一套代码。
 * 【所属层次】核心层（app/Core），介于驱动层与业务层之间。
 * 【调用关系】RTOS 宿主：本文件的 vBmCoreTask 每 1ms 调一次 vBmCoreTick()；
 *             裸机宿主：main 的 1ms 节拍直接调 vBmCoreTick()。
 *             向下调用 vKeyScanStep()（key/）与 vDMMProcess()（DmmAndGui/）。
 * 【关键流程】1ms 计数 → 每 10 次（10ms）做一轮按键扫描 + DMM 处理。
 */
#include "bmcore.h"
#include "dmm.h"
#include "keyTask.h"
#include <sys/_intsup.h>

// 域 A 的确定性节拍：1 ms tick，软件分频出 10 ms 按键扫描和 10 Hz DMM
// 只做短活：没有阻塞、没有 malloc、没有锁；长活仍在域 B 的 LCD/UART 任务里
// 分频系数：10 × 1ms = 10ms（按键扫描周期、DMM 10Hz 周期）。
// 该值同时被按键消抖和 DMM 刷新率引用，改动需同步评估两者。
#define BMCORE_DIV_10MS 10

#ifndef BM_BAREMETAL
/* RTOS 宿主的任务句柄：vBmCoreInit() 创建任务后写入，供内存监控注册读取；
 * 只在调度器启动前写一次，之后只读，故不需要 volatile。 */
static TaskHandle_t xBmCoreTask = NULL;
#endif

// 调试用：可在调试器里看 BmCore 是否在跑、10 Hz 是否在走
// 写者：仅 vBmCoreTick()（任务上下文，单写者）；读者：调试器/统计代码。
// volatile 防止循环里被优化掉，保证 Watch 能看到实时值。
static volatile uint32_t g_bmCoreTicks = 0;
static volatile uint32_t g_bmCoreDmmTicks = 0;

/**
  * @brief  域 A 的 1ms 核心步进：累加计数，每 10ms 执行一次按键扫描与 DMM 处理。
  * @param  无
  * @retval 无
  * @note   非阻塞、不加锁、不申请内存，因此既可在 RTOS 任务里调用，
  *         也可在裸机 1ms 节拍里调用；内部使用 static 分频计数器保存状态。
  */
void vBmCoreTick(void)
{
    static uint32_t ulDiv10ms = 0;

    g_bmCoreTicks++;

    if(++ulDiv10ms >= BMCORE_DIV_10MS)
    {
        ulDiv10ms = 0;

        vKeyScanStep(); // 10 ms 按键扫描：只入队，回调仍在 KEYWORK/KEYSLOW
        vDMMProcess();  // 消费 ADC ISR 的 raw 快照，发布 DMM 邮箱/事件位

        g_bmCoreDmmTicks++;
    }
}

#ifndef BM_BAREMETAL
/**
  * @brief  RTOS 宿主下的 BmCore 任务：以绝对 1ms 周期调用 vBmCoreTick()。
  * @param  pvParameters 未使用
  * @retval 无（永不返回）
  * @note   使用 vTaskDelayUntil 保证周期稳定、不累积漂移；普通任务上下文。
  */
static void vBmCoreTask(void *pvParameters)
{
    (void)pvParameters;

    TickType_t xLastWake = xTaskGetTickCount();

    for(;;)
    {
        vTaskDelayUntil(&xLastWake, pdMS_TO_TICKS(1));
        vBmCoreTick(); // 只保留“RTOS 宿主”的 1 ms 等待，核心逻辑在 vBmCoreTick()
    }
}

/**
  * @brief  创建 RTOS 宿主的 BmCore 任务（仅在非裸机构建中可用）。
  * @param  无
  * @retval 无
  * @note   必须在 vTaskStartScheduler() 之前调用；创建失败由 configASSERT 拦截。
  */
void vBmCoreInit(void)
{
    // 优先级 3：高于按键/浮点换算（2），低于软件定时器服务（4）
    xTaskCreate(vBmCoreTask, "BmCore", BMCORE_TASK_STACK_WORDS, NULL, 3, &xBmCoreTask);
    configASSERT(xBmCoreTask != NULL);
}

/**
  * @brief  取出 BmCore 任务句柄，供内存监控等模块注册使用。
  * @param  无
  * @retval BmCore 任务句柄；任务尚未创建时为 NULL
  * @note   纯读取，可在任意上下文调用。
  */
TaskHandle_t xBmCoreGetTaskHandle(void)
{
    return xBmCoreTask;
}
#endif
