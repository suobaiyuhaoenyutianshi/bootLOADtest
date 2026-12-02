/*
 * waveform_generator.h —— 信号发生器（DAC）接口
 *
 * 【文件作用】声明信号发生器的初始化、波形形状与频率设置。
 * 【所属层次】应用驱动层（app/DmmAndGui），上层是 general_panel，下层是 DAC/TIM5/DMA2。
 * 【调用关系】main.c → vWaveGenInit()；general_panel 的按键回调 →
 *             vWaveGenSetShape()/vWaveGenSetFrequency()。
 */
#ifndef GUI_WAVEFORM_GENERATOR_H_
#define GUI_WAVEFORM_GENERATOR_H_

#include <stdint.h>

//波形形状，与 general_panel.h 的 waveShap_t 一一对应
//0 - OFF，1 - Sin，2 - Triangle，3 - Square

/**
 * @brief 初始化信号发生器（DAC + TIM5 + DMA，输出引脚 PA4/DAC_OUT1）。
 * @param 无
 * @retval 无
 * @note 必须在调度器启动前调用；内部会立即装载 1kHz 正弦并开始输出。
 */
void vWaveGenInit(void);

/**
 * @brief 设置波形形状。
 * @param ucShape 0-OFF，1-Sin，2-Triangle，3-Square
 * @retval 无
 * @note 会重填波表并重启 DAC，属毫秒级操作，应在 KEYSLOW 任务中调用。
 */
void vWaveGenSetShape(uint8_t ucShape);

/**
 * @brief 设置波形频率。
 * @param fFrequency 目标频率，单位 Hz
 * @retval 无
 * @note 会重算采样率/每周期点数并重启 DAC，属毫秒级操作。
 */
void vWaveGenSetFrequency(float fFrequency);

#endif
