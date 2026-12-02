/*
 * KEY2.c —— KEY2（PA8）按键实例
 *
 * 【文件作用】描述 KEY2 的引脚、路由方式和按下回调，并接入通用扫描器。
 * 【所属层次】应用层输入模块（app/key）。
 * 【调用关系】vKeyScanStep() → key2Scan() → vkeyOneSca(&Key2)；
 *             按下后经 xKeysQue → KEYWORK 任务 → key2Callback()。
 * 【回调动作】切换到缩放（Scale）面板，取消其它面板选中。
 */
#include "KEY2.h"
#include "general_panel.h"
#include "key.h"
#include "Run_mode_panel.h"
#include "cursor_panel.h"
#include "scale_panel.h"
#include "stm32f1xx_hal_gpio.h"

/* KEY2 的按键对象：初始化后由扫描器读取/更新 pre。 */
key_Handle Key2;

/**
 * @brief 读取 KEY2 引脚电平。
 * @param 无
 * @retval GPIO_PIN_RESET(按下)/GPIO_PIN_SET(松开)
 * @note  纯读寄存器，扫描上下文调用。
 */
GPIO_PinState key2ReadPin(void){
    return HAL_GPIO_ReadPin(KEY2PORT, KEY2PIN);
}

/**
 * @brief KEY2 按下回调：切换到缩放面板，并取消其它面板选中。
 * @param args 未使用
 * @retval 无
 * @note  在 KEYWORK 任务上下文执行，只改 UI 状态并置重绘事件位。
 */
void key2Callback(void* args){
    (void)args;
    vSelected_SCALE_panel();
    vCancel_general_panel();
    vCancel_RUN_mode_panel();
    DeselectCursorPanel();
    // TODO: Key2 按下要执行的动作
}

/**
 * @brief 扫描一次 KEY2。
 * @param 无
 * @retval 无
 * @note  由 10ms 扫描节拍调用。
 */
void key2Scan(void){
    vkeyOneSca(&Key2);
}

/**
 * @brief 初始化 KEY2：填编号、路由、回调与读引脚函数。
 * @param 无
 * @retval 无
 * @note  必须在扫描开始前调用；裸机宿主不挂 UI 回调。
 */
void key2Init(void){
    Key2.id = 2;
    Key2.rounte = ROUTE_QUEUE;
    Key2.xSem   = NULL;
    Key2.Init.arg = NULL;
#ifdef BM_BAREMETAL
    Key2.Init.ClickCallback = NULL;
#else
    Key2.Init.ClickCallback = key2Callback;
#endif
    Key2.Init.keyReadPin    = key2ReadPin;
    keyInit(&Key2);
}