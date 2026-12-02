/*
 * waveFormCapture.h —— 示波器波形采集接口
 *
 * 【文件作用】声明采集器初始化、采样率设置、可显示数据获取及任务句柄查询。
 * 【所属层次】应用业务层（app/DmmAndGui），下层是 ADC+TIM3+DMA+EXTI 驱动。
 * 【调用关系】main.c → WaveCaptureInit()；scale_panel → WaveCaptureSetSampleRate()；
 *             waveform_panel → waveDate()/uWaveCaptureGetSampleRate()；
 *             main.c 用 xWaveCaptureGetTaskHandle() 注册内存监控。
 * 【数据流】EXTI3 触发 → ADC DMA 填 fRawBuffer → 浮点任务换算到 fWaveform
 *           → 置 WAVEFORM_PANEL_REPAINT_BIT → LCD 任务绘制。
 */
#ifndef GUI_WAVE_CAPTURE_H_
#define GUI_WAVE_CAPTURE_H_
#include"stdint.h"
#include "FreeRTOS.h"
#include "task.h"

/* 浮点换算任务的栈深度（单位：字）。
 * 创建任务和内存监控注册共用这一个宏：如果两处各写一个 128，
 * 以后改了一处忘了另一处，监控算出来的占用百分比就是错的。 */
#define WAVE_CAPTURE_TASK_STACK_WORDS   ( 128 )

/**
 * @brief 初始化波形捕捉器：启动 TIM3、创建两个软件定时器与浮点换算任务。
 * @param 无
 * @retval 无
 * @note  必须在调度器启动前调用；会立即启动强制触发定时器。
 */
void WaveCaptureInit(void);

/* 取浮点换算任务（float_archIT）的句柄，供内存监控注册。
 * 它是示波器最重的业务任务：每帧要对 1024 个 ADC 码值做浮点换算，
 * 之前没进监控名单，等于监控里缺了最该看的那一项。 */
/**
 * @brief 获取浮点换算任务句柄。
 * @param 无
 * @retval 任务句柄；未初始化时为 NULL
 */
TaskHandle_t xWaveCaptureGetTaskHandle(void);

/**
 * @brief 获取当前可显示的波形数据。
 * @param 无
 * @retval 指向"已发布"那一块双缓冲的指针，长度固定 1024 点，单位 V
 */
float * waveDate(void);

/**
 * @brief 设置采样率（改写 TIM3 的 PSC/ARR，1024 点对应一屏）。
 * @param Psc 预分频值（写入寄存器，实际分频为 Psc+1）
 * @param Arr 自动重装值（实际周期为 Arr+1）
 * @retval 无
 * @note 在按键上下文调用；会停/启 TIM3 并刷新 Hold-Off 定时器。
 */
void WaveCaptureSetSampleRate(uint16_t Psc, uint16_t Arr);

/**
 * @brief 获取当前采样率。
 * @param 无
 * @retval 采样率，单位 Hz（由 TIM3 寄存器实时反算）
 */
uint32_t uWaveCaptureGetSampleRate(void);

#endif
