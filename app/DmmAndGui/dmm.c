/*
 * dmm.c —— DMM / 电源电压 / 触发电平采集与换算
 *
 * 【文件作用】把 ADC 注入组采到的 4 路原始码值换算成工程量：
 *             万用表读数、稳压电源电压、触发电平，并发布给 UI。
 * 【所属层次】应用业务层（app/DmmAndGui）。
 * 【调用关系】vDMMInit 由 main.c 调用；HAL_ADCEx_InjectedConvCpltCallback 在中断里
 *             写快照；vDMMProcess 由 BmCore 每 10ms 调用做浮点换算；
 *             UI（label_dmm/label_pwr/waveform_panel）通过 xDMMGetData 读取。
 * 【关键流程】中断只做 4 次寄存器读 + 序号自增；换算全部搬到任务，避免占用中断。
 */
#include "dmm.h"
#include "main.h"
#include "portmacro.h"
#include "projdefs.h"
#include "stm32f103xe.h"
#include "stm32f1xx_hal_adc.h"
#include "stm32f1xx_hal_adc_ex.h"
#include "stm32f1xx_hal_tim.h"
#include <stdint.h>
#include "LCD_TASK.h"
#include "FreeRTOS.h"
#include "event_groups.h"
/* 最近一次由 VREFINT 反推出的 VDDA，供其它模块换算共用。
 * 写者：vDMMProcess（任务上下文）；读者：波形换算任务/各 UI。
 * 32 位 float 在 Cortex-M3 上单次读写是原子的，且只在任务间共享，故无需 volatile。 */
static float fVddaNow = 3.3f; // 最近一次由 VREFINT 反推出的 VDDA，供其它模块换算共用

// 域 A 边界：ISR 只写快照 + 序号，BmCore 在任务里消费；seq 用于判断有没有新帧
/* 4 路原始 ADC 码值（0~4095）：rank1=DMM、rank2=VREFINT、rank3=电源、rank4=触发。
 * 写者：ADC 注入完成中断；读者：vDMMProcess。
 * volatile 保证任务每次都从内存读，配合下面的"序号双读"实现无锁快照。 */
static volatile uint16_t s_dmmRaw[4] = {0};
/* 帧序号：ISR 每写完一帧 +1。任务读前后各取一次，若不等说明读到一半被中断打断，重读。 */
static volatile uint32_t s_dmmSeq = 0;
/* 任务侧已处理到的序号，用于跳过多余的重复帧；仅 vDMMProcess 读写。 */
static uint32_t s_dmmSeqSeen = 0;

#ifdef BM_BAREMETAL
// 裸机宿主：不建队列/事件组，用静态快照 + 新数据标志代替
static DMMData_t s_bmDmmData;
static volatile uint8_t s_bmDmmNew = 0;
#else
/* 邮箱深度 1，仅本文件可见；xQueueOverwrite 保证里面永远是最新一帧。 */
static QueueHandle_t  xMailbox; // 邮箱句柄，静态全局变量，仅文件内部可见
extern EventGroupHandle_t xEventLcd;
#endif

static DMMRange_t DMM_GetRange(void);
static float prvCalcDMMValue(float fVadc, DMMRange_t eRange);
extern ADC_HandleTypeDef hadc1;
extern TIM_HandleTypeDef htim2;


/**
 * @brief 初始化 DMM 采集链路：建邮箱、开 DWT 周期计数、启动 TIM2 与 ADC 注入组。
 * @param 无
 * @retval 无
 * @note  必须在调度器启动前调用；HAL_ADCEx_InjectedStart_IT 之后 ISR 开始写快照。
 */
void vDMMInit(void){
#ifndef BM_BAREMETAL
    xMailbox = xQueueCreate(1,sizeof(DMMData_t));//邮箱
#endif

    // 打开 DWT 周期计数器，供 ISR/BmCore 统计耗时
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;

    HAL_TIM_Base_Start(&htim2);
    HAL_ADCEx_Calibration_Start(&hadc1);
    HAL_ADCEx_InjectedStart_IT(&hadc1);

}
/**
 * @brief 取最近一次 DMM 数据（阻塞式 peek，不消费邮箱）。
 * @param 无
 * @retval 最近的 DMMData_t 副本
 * @note  RTOS 宿主下队列为空会阻塞；裸机宿主直接返回静态快照。
 *        只应在任务上下文调用，中断里请改用 xDMMTryGetData。
 */
DMMData_t xDMMGetData(void){
#ifdef BM_BAREMETAL
    return s_bmDmmData;
#else
    DMMData_t DMM;
    xQueuePeek(xMailbox,&DMM,portMAX_DELAY);
    return DMM;
#endif
}

// 非阻塞取最新 DMM 数据：RTOS 宿主走 0 超时 peek，裸机宿主读静态快照
/**
 * @brief 非阻塞取最新 DMM 数据。
 * @param pData 输出参数，取到数据时写入
 * @retval 1=取到数据，0=暂无数据
 * @note  RTOS 宿主用 0 超时 peek，不会阻塞；裸机宿主读取后清除新数据标志。
 */
uint8_t xDMMTryGetData(DMMData_t *pData){
#ifdef BM_BAREMETAL
    if(!s_bmDmmNew) return 0;
    *pData = s_bmDmmData;
    s_bmDmmNew = 0;
    return 1;
#else
    return (xQueuePeek(xMailbox, pData, 0) == pdPASS) ? 1 : 0;
#endif
}

//
// @作用：获取最近一次由 VREFINT 反推出的 VDDA
// @返回：VDDA，单位 V。上电到第一次注入采样完成前返回 3.3
// @说明：纯读取，任意上下文可调用；该值与真实供电同步，用于所有 ADC 码值换算。
//
float fGetVdda(void){
    return fVddaNow;
}

//
// @作用：获取万用表的当前挡位
// @返回：挡位值。eDMMRange2V - 2V电压挡 eDMMRange10V - 10V电压挡 eDMMRange50V - 50V电压挡
//           eDMMRange1kOhm - 1k电阻挡 eDMMRange10kOhm - 10k电阻挡 eDMMRange100kOhm - 100k电阻挡
//           eDMMRange1MOhm - 1M电阻挡
// @说明：拨盘输出高电平表示选中该挡；全部为低时落到 else 分支，默认 1k 挡。
//         优先级顺序即 if-else 链顺序，多挡同时为高时以靠前的为准。
//
static DMMRange_t DMM_GetRange(void)
{
	DMMRange_t range = eDMMRange2V;

	if(HAL_GPIO_ReadPin(DMM50V_GPIO_Port, DMM50V_Pin) == GPIO_PIN_SET)
	{
		range = eDMMRange50V; // 50V
	}
	else if(HAL_GPIO_ReadPin(DMM10V_GPIO_Port, DMM10V_Pin) == GPIO_PIN_SET)
	{
		range = eDMMRange10V; // 10V
	}
	else if(HAL_GPIO_ReadPin(DMM2V_GPIO_Port, DMM2V_Pin) == GPIO_PIN_SET)
	{
		range = eDMMRange2V; // 2V
	}
	else if(HAL_GPIO_ReadPin(DMM10kOhm_GPIO_Port, DMM10kOhm_Pin) == GPIO_PIN_SET)
	{
		range = eDMMRange10kOhm; // 10kOhm
	}
	else if(HAL_GPIO_ReadPin(DMM100kOhm_GPIO_Port, DMM100kOhm_Pin) == GPIO_PIN_SET)
	{
		range = eDMMRange100kOhm; // 100kOhm
	}
	else if(HAL_GPIO_ReadPin(DMM1MOhm_GPIO_Port, DMM1MOhm_Pin) == GPIO_PIN_SET)
	{
		range = eDMMRange1MOhm; // 1MOhm
	}
	else
	{
		range = eDMMRange1kOhm; // 1kOhm
	}

	return range;
}

//
// @作用：根据ADC的结果和万用表的挡位计算最终结果
// @参数：fVadc - 运放输出电压，单位 V；eRange - 当前挡位
// @返回：电压档为被测电压(V)，电阻档为被测电阻(Ω)
// @说明：fVin = fVadc*2-2 是前端运放的 ±2V 偏置还原（中点 1V 对应 0V 输入）；
//         电压挡按分压比放大（2V:×1，10V:×5，50V:×25）。
//         电阻挡用分压公式 Rx=fVin/(2.5-fVin)*R0，再与 2M 并联修正得实际值。
//
static float prvCalcDMMValue(float fVadc, DMMRange_t eRange)
{
	float result;

	float fVin = fVadc * 2.0f - 2.0f;

	if(eRange == eDMMRange2V) // 电压档2V
	{
		result = fVin * 1.0f;
	}
	else if(eRange == eDMMRange10V) // 电压档10V
	{
		result = fVin * 5.0f;
	}
	else if(eRange == eDMMRange50V) // 电压档50V
	{
		result = fVin * 25.0f;
	}
	else // 以下为电阻档
	{
		float R0, R1, Rx;

		if(eRange == eDMMRange1kOhm) // 电阻档1k
		{
			R0 = 200.0f;
		}
		else if(eRange == eDMMRange10kOhm) // 电阻档10k
		{
			R0 = 2000.0f;
		}
		else if(eRange == eDMMRange100kOhm) // 电阻档100k
		{
			R0 = 2.0e4f;
		}
		else  // 电阻档1M
		{
			R0 = 2.0e5f;
		}

		R1 = 2.0e6f;
		Rx = fVin / (2.5 - fVin) * R0;

		result = R1 * Rx / (R1 - Rx);
	}

	return result;
}
// @作用：BmCore 每 10 ms 调用一次，把 ISR 采集到的 raw 快照算成 DMM/电源/触发电平
// @说明：单写者（ISR）+ 序号快照；这里在任务上下文写邮箱和事件组，不再占用中断
/**
 * @brief 消费 ISR 的 raw 快照，换算并发布 DMM 数据（10Hz）。
 * @param 无
 * @retval 无
 * @note  运行在 BmCore 任务上下文；RTOS 宿主用 xQueueOverwrite 发布最新值并置重绘位。
 */
void vDMMProcess(void){
	uint32_t seq1, seq2;
	uint16_t raw[4];

	// ISR 写 raw 后 seq++；任务读的过程中如果被 ISR 抢占，序号会变化，重读一次
	do {
		seq1 = s_dmmSeq;
		raw[0] = s_dmmRaw[0];
		raw[1] = s_dmmRaw[1];
		raw[2] = s_dmmRaw[2];
		raw[3] = s_dmmRaw[3];
		seq2 = s_dmmSeq;
	} while(seq1 != seq2);

	if(seq1 == s_dmmSeqSeen){
		return; // 没有新的一帧
	}
	s_dmmSeqSeen = seq1;

	if(raw[1] == 0){
		return; // VREFINT 还没准备好，等下一帧
	}

	// VREFINT 出厂值约 1.205V（F103 数据手册），12 位满量程 4095：
	// 已知基准码值反推实际模拟供电 VDDA，消除"标称 3.3V 实际偏高/偏低"的误差。
	fVddaNow = 4095.0f / raw[1] * 1.205f;

	// 万用表模块的运算放大电路的输出电压
	float fVdmm_adc = raw[0] / 4095.0f * fVddaNow;

	// 稳压电源模块的输出电压（前端 1/6 分压，故码值电压再 ×6 还原）
	float fVpwr = raw[2] / 4095.0f * fVddaNow * 6.0f;

	DMMRange_t eDMMRange = DMM_GetRange(); // 获取当前挡位
	float fDMMValue = prvCalcDMMValue(fVdmm_adc, eDMMRange); // 计算结果

	// 触发电平：PA0 电位器（ADC1_IN0）供外部比较器作参考，同时由注入组
	// 第 4 路读回，用于屏幕画触发电平参考线。换算与波形通道保持一致。
	float fTriggerLevel = raw[3] / 4095.0f * fVddaNow * 2.0f - 2.0f;

	DMMData_t xDmmData;
	xDmmData.eDMMRange = eDMMRange;
	xDmmData.fDMMValue = fDMMValue;
	xDmmData.fVpwr = fVpwr;
	xDmmData.fTriggerLevel = fTriggerLevel;

#ifdef BM_BAREMETAL
	s_bmDmmData = xDmmData;
	s_bmDmmNew = 1;
#else
	xQueueOverwrite(xMailbox, &xDmmData);
	xEventGroupSetBits(xEventLcd, PWR_LABLE_REPAINT_BIT | DMM_LABLE_REPAINT_BIT);
#endif
}

/**
 * @brief ADC 注入组转换完成回调（中断上下文）：抓取 4 路码值并递增帧序号。
 * @param hadc 触发回调的 ADC 句柄
 * @retval 无
 * @note  只做寄存器读取与序号自增，不做浮点运算；清 JEOC 后重新使能注入中断，
 *        否则 STM32F1 的注入组只转换一轮就停。
 */
void HAL_ADCEx_InjectedConvCpltCallback(ADC_HandleTypeDef* hadc){
	if(hadc->Instance==ADC1){
		// ISR 只做 4 次寄存器读取 + 序号递增；浮点计算搬到 BmCore
		s_dmmRaw[0] = HAL_ADCEx_InjectedGetValue(hadc, ADC_INJECTED_RANK_1);
		s_dmmRaw[1] = HAL_ADCEx_InjectedGetValue(hadc, ADC_INJECTED_RANK_2);
		s_dmmRaw[2] = HAL_ADCEx_InjectedGetValue(hadc, ADC_INJECTED_RANK_3);
		s_dmmRaw[3] = HAL_ADCEx_InjectedGetValue(hadc, ADC_INJECTED_RANK_4);
		s_dmmSeq++;

		__HAL_ADC_CLEAR_FLAG(hadc, ADC_FLAG_JEOC);
		__HAL_ADC_ENABLE_IT(hadc, ADC_IT_JEOC);
	}
}