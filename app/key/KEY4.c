/*
 * KEY4.c —— KEY4（PC0）按键实例
 *
 * 【文件作用】描述 KEY4 的引脚、路由方式和按下回调，并接入通用扫描器。
 * 【所属层次】应用层输入模块（app/key）。
 * 【调用关系】vKeyScanStep() → key4Scan() → vkeyOneSca(&Key4)；
 *             按下后经 xKeysQue → KEYWORK 任务 → key4Callback()。
 * 【回调动作】切换到信号发生器（General）面板，取消其它面板选中。
 */
#include "KEY4.h"
#include "key.h"
#include "Run_mode_panel.h"
#include "cursor_panel.h"
#include "scale_panel.h"
#include "general_panel.h"
#include "stm32f1xx_hal_gpio.h"
#include "Run_mode_panel.h"

/* KEY4 的按键对象：初始化后由扫描器读取/更新 pre。 */
key_Handle Key4;

/**
 * @brief 读取 KEY4 引脚电平。
 * @param 无
 * @retval GPIO_PIN_RESET(按下)/GPIO_PIN_SET(松开)
 * @note  纯读寄存器，扫描上下文调用。
 */
GPIO_PinState key4ReadPin(void){
    return HAL_GPIO_ReadPin(KEY4PORT, KEY4PIN);
}

/**
 * @brief KEY4 按下回调：切换到信号发生器面板，并取消其它面板选中。
 * @param args 未使用
 * @retval 无
 * @note  在 KEYWORK 任务上下文执行，只改 UI 状态并置重绘事件位。
 */
void key4Callback(void* args){
    (void)args;
    vCancel_RUN_mode_panel();
    DeselectCursorPanel();
    vCancel_SCALE_panel();
    vSelected_general_panel();
    // TODO: Key4 按下要执行的动作
}

/**
 * @brief 扫描一次 KEY4。
 * @param 无
 * @retval 无
 * @note  由 10ms 扫描节拍调用。
 */
void key4Scan(void){
    vkeyOneSca(&Key4);
}

/**
 * @brief 初始化 KEY4：填编号、路由、回调与读引脚函数。
 * @param 无
 * @retval 无
 * @note  必须在扫描开始前调用；裸机宿主不挂 UI 回调。
 */
void key4Init(void){
    Key4.id = 4;
    Key4.rounte = ROUTE_QUEUE;
    Key4.xSem   = NULL;
    Key4.Init.arg = NULL;
#ifdef BM_BAREMETAL
    Key4.Init.ClickCallback = NULL;
#else
    Key4.Init.ClickCallback = key4Callback;
#endif
    Key4.Init.keyReadPin    = key4ReadPin;
    keyInit(&Key4);
}