/*
 * dmm.h —— 数字万用表与电源/触发电平采集接口
 *
 * 【文件作用】定义 DMM 挡位枚举与测量结果结构，声明初始化、采样处理与读取接口。
 * 【所属层次】应用业务层（app/DmmAndGui），下层是 ADC/TIM 驱动，上层是 LCD/波形面板。
 * 【调用关系】main.c → vDMMInit()；BmCore → vDMMProcess()；
 *             label_dmm.c / label_pwr.c / waveform_panel.c → xDMMGetData()。
 * 【数据流】ADC 注入中断写 raw 快照 → vDMMProcess 换算 → 邮箱/静态快照 → UI 读取。
 */
#ifndef DMM_Gui_H
#define DMM_Gui_H
#include "main.h"

typedef enum
{
	eDMMRange2V,      // 2V电压挡
	eDMMRange10V,     // 10V电压挡
	eDMMRange50V,     // 50V电压挡
	eDMMRange1kOhm,   // 1k电阻档
	eDMMRange10kOhm,  // 10k电阻档
	eDMMRange100kOhm, // 100k电阻档
	eDMMRange1MOhm,   // 1M电阻档
} DMMRange_t;

typedef struct
{
	DMMRange_t eDMMRange; // 万用表的挡位
	float fDMMValue; // 万用表的测量结果
	float fVpwr; // 稳压电源模块的电压
	float fTriggerLevel; // 触发电平，单位 V
} DMMData_t;
/* DMMData_t 单位约定：电压挡 fDMMValue 单位 V，电阻挡单位 Ω；
 * fVpwr 为电源模块电压(V)；fTriggerLevel 为波形纵轴触发电平(V，-2~+2)。 */

/**
 * @brief 初始化 DMM 采集链路：建邮箱、开 DWT、启动 TIM2 与 ADC 注入组。
 * @param 无
 * @retval 无
 * @note  必须在调度器启动前调用；启动注入中断后 raw 快照会持续更新。
 */
void vDMMInit(void);
/**
 * @brief 消费 ISR 的 raw 快照并发布 DMM 邮箱/事件位（10Hz）。
 * @param 无
 * @retval 无
 * @note  在 BmCore 的 10ms 分频中调用，任务上下文，非阻塞。
 */
void vDMMProcess(void); // BmCore 10 Hz 调用：消费 ISR 的 raw 快照并发布 DMM 邮箱
/**
 * @brief 取最近一次 DMM 数据（阻塞式 peek）。
 * @param 无
 * @retval 最近的 DMMData_t 副本
 * @note  RTOS 宿主下队列为空时会阻塞等待；只应在任务上下文调用。
 */
DMMData_t xDMMGetData(void);
/**
 * @brief 非阻塞取最新 DMM 数据。
 * @param pData 输出参数，取到数据时写入
 * @retval 1=取到新数据，0=暂无数据（不阻塞）
 * @note  裸机宿主用静态快照 + 新数据标志实现；RTOS 宿主用 0 超时 peek。
 */
uint8_t xDMMTryGetData(DMMData_t *pData); // 非阻塞取最新数据；裸机 main 循环用
/**
 * @brief 获取最近一次由 VREFINT 反推出的 VDDA。
 * @param 无
 * @retval VDDA，单位 V；首次采样完成前返回默认 3.3
 * @note  纯读取，任意上下文可调用。
 */
float fGetVdda(void); // 获取最近一次由 VREFINT 反推出的 VDDA

#endif