/*
 * KEY1.c —— KEY1（PC9）按键实例
 *
 * 【文件作用】描述 KEY1 的引脚、路由方式和按下回调，并把它接入通用扫描器。
 * 【所属层次】应用层输入模块（app/key）。
 * 【调用关系】vKeyScanStep() → key1Scan() → vkeyOneSca(&Key1)；
 *             按下后经 xKeysQue → KEYWORK 任务 → key1Callback()。
 * 【回调动作】取消游标/缩放/信号发生器面板选中，切换到"运行模式"面板。
 */
#include "KEY1.h"
#include "key.h"
#include "main.h"
#include "general_panel.h"
#include "scale_panel.h"

#include "cursor_panel.h"
#include "Run_mode_panel.h"
#include "stm32f1xx_hal_def.h"
#include "stm32f1xx_hal_gpio.h"
#include "Run_mode_panel.h"
/* KEY1 的按键对象：全局唯一实例，初始化后由扫描器反复读取。
 * 所有人都在调度器启动前写（key1Init），运行期只有一个扫描任务读/更新 pre。 */
key_Handle Key1;
GPIO_PinState key1ReadPin(void);
//队列数量（当前未使用，保留自早期版本）
#define ucQuNum 4
//存放任务指针（当前未使用，保留自早期版本）
QueueHandle_t xKey1Que;
/**
 * @brief 扫描一次 KEY1。
 * @param 无
 * @retval 无
 * @note  由 10ms 扫描节拍调用。
 */
void key1Scan(void){

    vkeyOneSca(&Key1);
}
/**
 * @brief 读取 KEY1 引脚电平。
 * @param 无
 * @retval GPIO_PIN_RESET(按下)/GPIO_PIN_SET(松开)
 * @note  纯读寄存器，可在扫描上下文安全调用。
 */
GPIO_PinState key1ReadPin(void){
    return HAL_GPIO_ReadPin(KEY1PORT,KEY1PIN);
}
/**
 * @brief KEY1 按下回调：切换到运行模式面板，并取消其它面板的选中。
 * @param args 未使用
 * @retval 无
 * @note  在 KEYWORK 任务上下文执行；只改 UI 状态并置事件位，不阻塞。
 */
void key1Callback(void* args){
    (void)args;
    // HAL_GPIO_WritePin(BUZZER1_GPIO_Port,BUZZER1_Pin,GPIO_PIN_SET);
    // vTaskDelay(pdMS_TO_TICKS(10));
    // HAL_GPIO_WritePin(GPIOC,GPIO_PIN_8,GPIO_PIN_RESET);
    // vTaskDelay(pdMS_TO_TICKS(1000));
    DeselectCursorPanel();
    vCancel_SCALE_panel();
    vCancel_general_panel();
    vSelected_RUN_mode_panel();
   // HAL_GPIO_WritePin()
}
/**
 * @brief 初始化 KEY1：填编号、路由、回调与读引脚函数。
 * @param 无
 * @retval 无
 * @note  必须在调度器启动前、扫描开始前调用；裸机宿主不挂 UI 回调。
 */
void key1Init(void){
    Key1.id = 1;
    Key1.rounte = ROUTE_QUEUE;
    Key1.xSem = NULL;
  Key1.Init.arg = NULL;
  Key1.rounte = ROUTE_QUEUE;
#ifdef BM_BAREMETAL
   Key1.Init.ClickCallback = NULL;
#else
   Key1.Init.ClickCallback = key1Callback;
#endif
    Key1.Init.keyReadPin = key1ReadPin;
    keyInit(&Key1);
}


