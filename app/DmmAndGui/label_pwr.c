/*
 * label_pwr.c —— 稳压电源电压标签
 *
 * 【文件作用】在屏幕底部显示稳压电源模块的输出电压（单位 V）。
 * 【所属层次】应用 UI 层（app/DmmAndGui）。
 * 【调用关系】LCD 任务在 PWR_LABLE_REPAINT_BIT 时调用 PwrLabel_Repaint()；
 *             数据来自 dmm.c 的 xDMMGetData().fVpwr。
 *
 *  Created on: Apr 9, 2026
 *      Author: liuyu
 */
#include "lcd.h"
#include "dmm.h"

// @作用：重绘稳压电源标签
/**
 * @brief 重绘电源电压标签：铺底后打印 "Pwr:" 与电压值。
 * @param 无
 * @retval 无
 * @note 由 LCD 任务调用；只读最新 DMM 数据。
 */
void PwrLabel_Repaint(void)
{
	// 绘制矩形背景
	LCD_SetCursor(6,215); // 设置光标到矩形的左上角点
	LCD_SetBrush(0xcccccc); // 设置矩形的填充颜色
	LCD_FillRect(90,15);   // 填充矩形，宽90像素、高15像素

	// 获取数字万用表的数据
	DMMData_t xDmmData = xDMMGetData();

	// 打印测量结果
	LCD_SetPen(0x000000); // 设置黑色画笔
	LCD_SetCursor(18, 226);
	LCD_PrintString("Pwr:");
	LCD_PrintFloatSI(xDmmData.fVpwr, 5, "V");
}
