/*
 * keyTask.c —— 按键扫描节拍与事件消费者
 *
 * 【文件作用】集中六路按键的初始化、周期扫描，以及两类消费者任务：
 *             KEYWORK（公共队列）与 KEYSLOW（慢回调队列）。
 * 【所属层次】应用层输入模块（app/key）。
 * 【调用关系】main.c 调 VkeyTotalInit() 建队列并初始化各键、创建两个消费者任务；
 *             vKeyScanTask（或裸机 BmCore 的 10ms 分频）调 vKeyScanStep()；
 *             vKeyScanStep → 各 keyXScan → key.c 的 vkeyOneSca。
 * 【关键流程】扫描只负责"发现按下并入队"，真正的 UI/硬件动作在消费者任务里执行，
 *             从而把扫描节拍（10ms）与慢动作（重算波表、重启 DAC）解耦。
 */
#include "keyTask.h"
#include "KEY1.h"
#include "key.h"
#include "main.h"
#include "projdefs.h"
#include "stm32f1xx_hal_def.h"

#include "KEY2.h"
#include "KEY3.h"
#include "KEY4.h"
#include "KEYU.h"
#include "KEYD.h"

/* 以下三个声明与 keyTask.h 重复，保留是为了让本文件单独阅读时也能看到接口；
 * 真正的参数说明以头文件为准。 */
void vKeyWorkerTask(void *pvArg);//消费者任务 队列
void VkeyTotalInit(void* pvArg);//是检测任务循环前的调用每个键的初始化  与创建消费者任务 队列QueueHandle_t xKeysQue 这个创建的大小是job_t 10个先
void vKeyScanStep(void);//单次扫描，由 BmCore 的 10 ms 分频调用



//消费者任务 队列
/**
 * @brief 公共按键消费者的任务体：从 xKeysQue 取 job_t 并执行回调。
 * @param pvArg 未使用
 * @retval 无（永不返回）
 * @note  阻塞在 xQueueReceive 上；回调在本任务上下文执行，
 *        因此回调里不能有超长阻塞，否则会拖慢 KEY1~KEY4 的响应。
 */
void vKeyWorkerTask(void *pvArg){
    (void)pvArg;
    job_t job;
    for(;;){
        if(xQueueReceive(xKeysQue,&job,portMAX_DELAY) == pdPASS){
          
            if (job.xfu != NULL) {
                job.xfu(job.arg);
            }
           // vTaskDelay(pdMS_TO_TICKS(13));
        }

    }


}

/* 慢回调的专用消费者：KEYU/KEYD 共用。
 * 与 vKeyWorkerTask 的唯一区别是它消费的是 xSlowKeyQue，所以重活（重算波表、
 * 重启 DAC/TIM5、改时基）不会堵住公共队列；同时只有一个执行者，天然串行。 */
/**
 * @brief 慢回调消费者的任务体：从 xSlowKeyQue 取 job_t 并执行回调。
 * @param pvArg 未使用
 * @retval 无（永不返回）
 * @note  阻塞在 xQueueReceive 上；本任务优先级 1，与 KEYWORK 相同，
 *        慢回调执行期间不会抢占 LCD 等更高优先级任务。
 */
void vKeySlowTask(void *pvArg){
    (void)pvArg;
    job_t job;
    for(;;){
        if(xQueueReceive(xSlowKeyQue,&job,portMAX_DELAY) == pdPASS){
            if (job.xfu != NULL) {
                job.xfu(job.arg);
            }
        }
    }
}
    
  
/* 旧注释：是检测任务循环前的调用每个键的初始化  与创建消费者任务 队列QueueHandle_t xKeysQue 这个创建的大小是job_t 10个先 */
/**
 * @brief 初始化六路按键并创建公共按键队列（消费者任务由 main.c 创建）。
 * @param pvArg 未使用
 * @retval 无
 * @note  必须在调度器启动前调用；裸机宿主跳过队列创建。
 *        队列深度 10、元素 job_t（ARM32 下 12 字节：id + 对齐 + 两个指针），
 *        足以缓冲一次连续按键。
 */
void VkeyTotalInit(void* pvArg){
    (void) pvArg;
#ifndef BM_BAREMETAL
    xKeysQue = xQueueCreate(10,sizeof(job_t)); // 队列项 = job_t，与发送/接收端一致
    configASSERT(xKeysQue != NULL);
#endif

    key1Init();
    key2Init();
    key3Init();
    key4Init();
    keyUInit();
    keyDInit();
    
}
// 单次扫描：原来在 KEYSCAN 任务里每 10 ms 做一次，现在由 BmCore 的 10 ms 分频调用
/**
 * @brief 扫描全部六路按键一次（无阻塞，只入队）。
 * @param 无
 * @retval 无
 * @note  由 BmCore 10ms 分频或 vKeyScanTask 调用，不可在中断里调用。
 */
void vKeyScanStep(void){
    key1Scan();
    key2Scan();
    key3Scan();
    key4Scan();
    keyUScan();
    keyDScan();
}

/* FreeRTOS 宿主的扫描任务：只负责按 10 ms 周期调 vKeyScanStep()。
 * 裸机宿主由 BmCore 的 1 ms 节拍分频调用同一个 vKeyScanStep()。 */
/**
 * @brief FreeRTOS 宿主下的按键扫描任务：10ms 周期扫描一次。
 * @param pvArg 未使用
 * @retval 无（永不返回）
 * @note  vTaskDelay 周期为 10ms；若 BmCore 也在扫描，二者只需保留其一。
 */
void vKeyScanTask(void *pvArg){
    (void)pvArg;
    for(;;){
        vKeyScanStep();
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}