/*
 * KEY3.c —— KEY3（PC15）按键实例
 *
 * 【文件作用】描述 KEY3 的引脚、路由方式和按下回调，并接入通用扫描器。
 * 【所属层次】应用层输入模块（app/key）。
 * 【调用关系】vKeyScanStep() → key3Scan() → vkeyOneSca(&Key3)；
 *             按下后经 xKeysQue → KEYWORK 任务 → key3Callback()。
 * 【回调动作】选中游标（Cursor）面板，取消其它面板选中。
 */
#include "KEY3.h"
#include "key.h"
#include "general_panel.h"

#include "Run_mode_panel.h"
#include "cursor_panel.h"
#include "scale_panel.h"
#include "stm32f1xx_hal_gpio.h"

/* KEY3 的按键对象：初始化后由扫描器读取/更新 pre。 */
key_Handle Key3;

/**
 * @brief 读取 KEY3 引脚电平。
 * @param 无
 * @retval GPIO_PIN_RESET(按下)/GPIO_PIN_SET(松开)
 * @note  纯读寄存器，扫描上下文调用。
 */
GPIO_PinState key3ReadPin(void){
    return HAL_GPIO_ReadPin(KEY3PORT, KEY3PIN);
}

/**
 * @brief KEY3 按下回调：选中游标面板，并取消其它面板选中。
 * @param args 未使用
 * @retval 无
 * @note  在 KEYWORK 任务上下文执行，只改 UI 状态并置重绘事件位。
 */
void key3Callback(void* args){
    (void)args;
    SelectCursorPanel();
    vCancel_general_panel();
    vCancel_RUN_mode_panel();
    vCancel_SCALE_panel();
    // TODO: Key3 按下要执行的动作
}

/**
 * @brief 扫描一次 KEY3。
 * @param 无
 * @retval 无
 * @note  由 10ms 扫描节拍调用。
 */
void key3Scan(void){
    vkeyOneSca(&Key3);
}

/**
 * @brief 初始化 KEY3：填编号、路由、回调与读引脚函数。
 * @param 无
 * @retval 无
 * @note  必须在扫描开始前调用；裸机宿主不挂 UI 回调。
 */
void key3Init(void){
    Key3.id = 3;
    Key3.rounte = ROUTE_QUEUE;
    Key3.xSem   = NULL;
    Key3.Init.arg = NULL;
#ifdef BM_BAREMETAL
    Key3.Init.ClickCallback = NULL;
#else
    Key3.Init.ClickCallback = key3Callback;
#endif
    Key3.Init.keyReadPin    = key3ReadPin;
    keyInit(&Key3);
}