/*
 * label_dmm.c —— 数字万用表读数标签
 *
 * 【文件作用】在屏幕底部左侧显示当前挡位与测量值（电压 V / 电阻 R）。
 * 【所属层次】应用 UI 层（app/DmmAndGui）。
 * 【调用关系】LCD 任务在 DMM_LABLE_REPAINT_BIT 时调用 DMMLabel_Repaint()；
 *             数据来自 dmm.c 的 xDMMGetData()（最近一次换算结果）。
 *
 *  Created on: Apr 7, 2026
 *      Author: liuyu
 */
#include "label_dmm.h"
#include "lcd.h"
#include "dmm.h"
#include "app_usart1_dma.h"
//
// @作用：重绘数字万用表标签
// @说明：挡位字符串数组的下标与 DMMRange_t 枚举一一对应，新增挡位时两处必须同步。
//
/**
 * @brief 重绘万用表标签：先铺底、再打印挡位名与测量值。
 * @param 无
 * @retval 无
 * @note 由 LCD 任务调用；xDMMGetData 在 RTOS 下可能阻塞等待邮箱，故不能在中断调用。
 */
void DMMLabel_Repaint(void)
{
	 

	// 绘制矩形背景
	LCD_SetCursor(110,215); // 设置光标到矩形的左上角点
	LCD_SetBrush(0xcccccc); // 设置矩形的填充颜色
	LCD_FillRect(120,15);   // 填充矩形，宽120像素、高15像素

	// 获取数字万用表的数据
	DMMData_t xDmmData = xDMMGetData();
//App_USART1_Printf("range=%d\n", xDmmData.eDMMRange);
	// 打印挡位信息
	const char *pccRangeStrs[] = {"DMM--2V:", "DMM-10V:", "DMM-50V:", "DMM--1k:", "DMM-10k:", "DMM100k:", "DMM--1M:"};

	LCD_SetCursor(116, 226); // 将光标设置到字符串的左下角
	LCD_SetPen(0x000000); // 设置画笔颜色为黑色

	const char *pcRangeStr = pccRangeStrs[xDmmData.eDMMRange]; // 获取挡位字符串

	LCD_PrintString(pcRangeStr); // 打印挡位信息

	// 确定单位到底是“V”还是“R”
	const char *pcUnit; // 单位字符串

	if(xDmmData.eDMMRange < eDMMRange1kOhm ) // 电压档
	{
		pcUnit = "V";
	}
	else // 电阻档
	{
		pcUnit = "R";
	}

	// 打印测量结果
	LCD_PrintFloatSI(xDmmData.fDMMValue, 6, pcUnit);
}
