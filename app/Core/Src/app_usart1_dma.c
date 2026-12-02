/*
 * app_usart1_dma.c —— USART1 的 DMA 打印框架
 *
 * 【文件作用】把"任意任务里的格式化打印"变成"入队 + 后台 DMA 发送"，
 *             避免阻塞型串口输出拖慢业务任务。
 * 【所属层次】应用层基础设施（app/Core）。
 * 【调用关系】业务层（memory_monitor、dmm、各 panel）调用 App_USART1_Printf()；
 *             本文件创建 UART1_TX 守门员任务，任务调用 HAL_UART_Transmit_DMA()；
 *             DMA 发送完成中断回调 HAL_UART_TxCpltCallback() 释放信号量唤醒任务。
 * 【数据流】App_USART1_Printf → pvPortMalloc 缓冲区 → xTxQueue →
 *           UART1_TX 任务 → HAL_UART_Transmit_DMA → 完成中断给 xTxDmaSem →
 *           任务释放缓冲区。
 */
// ======================== 头文件包含 ========================
#include "app_usart1_dma.h"
#include "main.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
/* UART1_TX 守门员任务句柄：App_USART1_Init() 写入，main.c 用它注册内存监控。
 * 均发生在调度器启动前/单线程阶段，之后只读，无需 volatile。 */
TaskHandle_t usart1;
// ======================== 引用外部硬件句柄 ========================
extern UART_HandleTypeDef huart1;
extern DMA_HandleTypeDef hdma_usart1_tx;
//extern uint32_t prio;
// ======================== 可调配置宏 ========================
/* 发送队列深度（条）：每条是一个 char* 指针。5 条足以吸收短时突发，
 * 又不至于在堆上囤积过多待发缓冲。 */
#define TX_QUEUE_LEN       5
/* 单条打印的最大长度（字节，不含结尾 '\0'）。超过直接丢弃，
 * 防止恶意/误用的超长格式化字符串耗尽堆内存。 */
#define MAX_PRINTF_LEN     256

// ======================== 静态全局变量 ========================
/* 待发送缓冲区的指针队列：由 App_USART1_Printf 生产、UART1_TX 任务消费。 */
static QueueHandle_t xTxQueue;
/* 二进制信号量：DMA 发送完成中断 Give，守门员任务 Take，用于等待一帧发完。 */
static SemaphoreHandle_t xTxDmaSem;

// ======================== DMA 发送完成中断回调 ========================
/* 累计 DMA 发送完成次数（调试计数）：仅中断上下文递增，volatile 供调试器观察。 */
volatile uint32_t tx_cplt_count = 0;
/**
  * @brief  UART DMA 发送完成回调（中断上下文）。
  * @param  huart 触发回调的 UART 句柄
  * @retval 无
  * @note   仅处理 USART1：递增计数并释放 xTxDmaSem，必要时触发任务切换。
  *         必须在 FreeRTOS 可管理的优先级范围内（本工程设 5），否则 FromISR 不安全。
  */
void HAL_UART_TxCpltCallback(UART_HandleTypeDef *huart) {
    if (huart->Instance == USART1) {
        tx_cplt_count++;
        BaseType_t xHigherPriorityTaskWoken = pdFALSE;
        if (xTxDmaSem != NULL) {
         xSemaphoreGiveFromISR(xTxDmaSem, &xHigherPriorityTaskWoken);
        }
        //xSemaphoreGiveFromISR(xTxDmaSem, &xHigherPriorityTaskWoken);
        portYIELD_FROM_ISR(xHigherPriorityTaskWoken);
    }
}
// ======================== 守门员任务 ========================
/**
  * @brief  UART1 发送守门员任务：串行地把队列里的缓冲区交给 DMA 发出。
  * @param  pvParameters 未使用
  * @retval 无（永不返回）
  * @note   阻塞在 xQueueReceive/xSemaphoreTake 上，普通任务上下文。
  *         超时 5s 用于兜底 DMA 中断丢失，避免任务永久挂死。
  */
static void vUSART1_TxGateKeeperTask(void *pvParameters)
{
    (void)pvParameters;
    //prio = NVIC_GetPriority(DMA1_Channel4_IRQn);
    char *tx_buffer;
    for (;;)
    {   
        // 1. 等待队列数据
        if (xQueueReceive(xTxQueue, &tx_buffer, portMAX_DELAY) != pdPASS)
            continue;
      
        // 2. 启动 DMA 发送
        if (HAL_UART_Transmit_DMA(&huart1, (uint8_t*)tx_buffer, strlen(tx_buffer)) != HAL_OK)
        {
            // 发送启动失败，释放内存并继续
            vPortFree(tx_buffer);
            continue;
        }

        // 3. 等待发送完成信号量（最多等待5秒）
        if (xSemaphoreTake(xTxDmaSem, pdMS_TO_TICKS(5000)) != pdPASS)
        {
            // 超时，可以打印错误（但不要用阻塞发送，以免影响）
            vPortFree(tx_buffer);
            continue;
        }

        // 4. 发送成功，释放内存
        vPortFree(tx_buffer);
    }
}

// ======================== 对外打印接口 ========================
/**
  * @brief  线程安全的格式化打印：格式化到堆缓冲区后入队，由 DMA 后台发送。
  * @param  fmt 格式化字符串（printf 风格）
  * @param  ... 可变参数
  * @retval 无
  * @note   队列满时会阻塞等待（portMAX_DELAY），不要在中断里调用。
  *         长度超过 MAX_PRINTF_LEN 或内存不足时静默丢弃，避免在日志路径上再阻塞。
  */
void App_USART1_Printf(const char *fmt, ...)
{
    //prio = NVIC_GetPriority(DMA1_Channel4_IRQn);
    va_list args;
    char *buf = NULL;
    int need_len;

    // 1. 计算长度
    va_start(args, fmt);
    need_len = vsnprintf(NULL, 0, fmt, args);
    va_end(args);

    if (need_len <= 0 || need_len > MAX_PRINTF_LEN)
        return;

    // 2. 分配内存
    buf = (char *)pvPortMalloc(need_len + 1);
    if (buf == NULL)
        return;

    // 3. 格式化写入
    va_start(args, fmt);
    vsnprintf(buf, need_len + 1, fmt, args);
    va_end(args);
    // prio = NVIC_GetPriority(DMA1_Channel4_IRQn);
    // 4. 入队
    if (xQueueSend(xTxQueue, &buf, portMAX_DELAY) != pdPASS)
    {
        vPortFree(buf);
    }
}

// ======================== 初始化函数 ========================
/**
  * @brief  初始化 USART1 DMA 打印框架：建队列、建信号量、创建守门员任务、开 DMA 中断。
  * @param  无
  * @retval 无
  * @note   必须在 vTaskStartScheduler() 之前调用；否则任务/队列尚不可用，
  *         且 HAL 的 DMA 完成中断可能在对象创建前到来。
  */
void App_USART1_Init(void)
{
    // 1. 创建发送队列
    xTxQueue = xQueueCreate(TX_QUEUE_LEN, sizeof(char *));
    configASSERT(xTxQueue != NULL);

    // 2. 创建二进制信号量（初始为空）
    xTxDmaSem = xSemaphoreCreateBinary();
    configASSERT(xTxDmaSem != NULL);

    // 3. 创建守门员任务
    configASSERT(xTaskCreate(vUSART1_TxGateKeeperTask, "UART1_TX", 256, NULL, 2, &usart1) == pdPASS);

    // 4. 使能 DMA 中断（此时信号量和队列已就绪）
    HAL_NVIC_EnableIRQ(DMA1_Channel4_IRQn);

     //prio = NVIC_GetPriority(DMA1_Channel4_IRQn);
}