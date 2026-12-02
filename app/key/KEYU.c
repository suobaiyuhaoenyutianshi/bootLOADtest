/*
 * KEYU.c —— KEYU（PC13，"上"键）按键实例
 *
 * 【文件作用】描述 KEYU 的引脚、慢队列路由方式和按下回调。
 * 【所属层次】应用层输入模块（app/key）。
 * 【调用关系】vKeyScanStep() → keyUScan() → vkeyOneSca(&KeyU)；
 *             事件进 xSlowKeyQue → KEYSLOW 任务 → keyUCallback()。
 * 【回调动作】把四个面板的当前参数各 +1（方向由各面板自行解释）。
 */
#include "KEYU.h"
#include "key.h"
#include "Run_mode_panel.h"
#include "stm32f1xx_hal_def.h"
#include "stm32f1xx_hal_gpio.h"
#include "general_panel.h"
#include "scale_panel.h"
#include "cursor_panel.h"
/* KEYU 的按键对象：初始化后由扫描器读取/更新 pre。 */
key_Handle KeyU;

/**
 * @brief 读取 KEYU 引脚电平。
 * @param 无
 * @retval GPIO_PIN_RESET(按下)/GPIO_PIN_SET(松开)
 * @note  纯读寄存器，扫描上下文调用。
 */
GPIO_PinState keyUReadPin(void){
    return HAL_GPIO_ReadPin(KEYU, KEYUPIN);
}
/**
 * @brief KEYU 按下回调：把各面板参数朝正方向调整（+1）。
 * @param args 未使用
 * @retval 无
 * @note  在 KEYSLOW 任务上下文执行；可能触发波表重算与 DAC 重启，故不能放公共队列。
 */
void keyUCallback(void* args){
    (void)args;
     vadjust_general_panel(1);
    vadjust_RUN_mode_panel(1);
    vadjust_SCALE_panel(1);
    AdjustCursorPanel(1);
    // TODO: KeyD 按下要执行的动作
}
/**
 * @brief 扫描一次 KEYU。
 * @param 无
 * @retval 无
 * @note  由 10ms 扫描节拍调用。
 */
void keyUScan(void){
    vkeyOneSca(&KeyU);
}

/* KEYU 和 KEYD 的回调会改 UI 参数，并通过 vWaveGenSet*() 重算最多 1000 点波表、
 * 重启 DAC 和 TIM5；在无 FPU 的 Cortex-M3 上是毫秒级操作，还可能卡在
 * xTimerChangePeriod 的阻塞等待里。所以它们不走公共队列，而是把 job_t 投到
 * xSlowKeyQue，由唯一的 KEYSLOW 任务（keyTask.c）按顺序执行：
 *   1) 公共队列（KEY1~KEY4）的响应时间不再受慢回调影响；
 *   2) 只有一个执行者，不会出现"上/下两个回调并发改同一批全局状态和 DAC/TIM5"。
 * 任务在 main.c 里创建，栈深度见 keyTask.h 的 TASK_STACK_KEY_SLOW。
 */
/**
 * @brief 初始化 KEYU：编号 5、走慢队列、挂上调回调与读引脚函数。
 * @param 无
 * @retval 无
 * @note  必须在扫描开始前调用；裸机宿主不挂 UI 回调。
 */
void keyUInit(void){
    KeyU.id = 5;
    KeyU.rounte = ROUTE_SLOW;
    KeyU.xSem   = NULL;   // 走慢队列，不需要信号量
    KeyU.Init.arg = NULL;
#ifdef BM_BAREMETAL
    KeyU.Init.ClickCallback = NULL;
#else
    KeyU.Init.ClickCallback = keyUCallback;
#endif
    KeyU.Init.keyReadPin    = keyUReadPin;
    keyInit(&KeyU);
}
