/*
 * KEYD.c —— KEYD（PC14，"下"键）按键实例
 *
 * 【文件作用】描述 KEYD 的引脚、慢队列路由方式和按下回调。
 * 【所属层次】应用层输入模块（app/key）。
 * 【调用关系】vKeyScanStep() → keyDScan() → vkeyOneSca(&KeyD)；
 *             事件进 xSlowKeyQue → KEYSLOW 任务 → keyDCallback()。
 * 【回调动作】把四个面板的当前参数各 -1。
 */
#include "KEYD.h"
#include "key.h"
#include "general_panel.h"
#include "scale_panel.h"
#include "stm32f1xx_hal_gpio.h"
#include "Run_mode_panel.h"
#include "cursor_panel.h"
/* KEYD 的按键对象：初始化后由扫描器读取/更新 pre。 */
key_Handle KeyD;

/**
 * @brief 读取 KEYD 引脚电平。
 * @param 无
 * @retval GPIO_PIN_RESET(按下)/GPIO_PIN_SET(松开)
 * @note  纯读寄存器，扫描上下文调用。
 */
GPIO_PinState keyDReadPin(void){
    return HAL_GPIO_ReadPin(KEYD, KEYPIN);   // KEYD 是端口，KEYPIN 是引脚
}

/**
 * @brief KEYD 按下回调：把各面板参数朝负方向调整（-1）。
 * @param args 未使用
 * @retval 无
 * @note  在 KEYSLOW 任务上下文执行；可能触发波表重算与 DAC 重启，故不能放公共队列。
 */
void keyDCallback(void* args){
    (void)args;
    vadjust_general_panel(-1);
    vadjust_RUN_mode_panel(-1);
    vadjust_SCALE_panel(-1);
    AdjustCursorPanel(-1);
    // TODO: KeyD 按下要执行的动作
}

/**
 * @brief 扫描一次 KEYD。
 * @param 无
 * @retval 无
 * @note  由 10ms 扫描节拍调用。
 */
void keyDScan(void){
    vkeyOneSca(&KeyD);
}

/**
 * @brief 初始化 KEYD：编号 6、走慢队列、挂下调回调与读引脚函数。
 * @param 无
 * @retval 无
 * @note  必须在扫描开始前调用；裸机宿主不挂 UI 回调。
 */
void keyDInit(void){
    /* 与 KEYU 一样走慢队列：回调会重算波表、重配 DAC/TIM5，
     * 交给唯一的 KEYSLOW 任务串行执行，避免堵公共队列和并发改硬件 */
    KeyD.id = 6;
    KeyD.rounte = ROUTE_SLOW;
    KeyD.xSem   = NULL;
    KeyD.Init.arg = NULL;
#ifdef BM_BAREMETAL
    KeyD.Init.ClickCallback = NULL;
#else
    KeyD.Init.ClickCallback = keyDCallback;
#endif
    KeyD.Init.keyReadPin    = keyDReadPin;
    keyInit(&KeyD);
}