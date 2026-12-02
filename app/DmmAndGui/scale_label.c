/*
 * scale_label.c —— 缩放读数标签
 *
 * 【文件作用】把当前 X 轴时基与 Y 轴幅度以国际单位制显示在屏幕左侧。
 * 【所属层次】应用 UI 层（app/DmmAndGui）。
 * 【调用关系】LCD 任务在 SCALE_LABEL_REPAINT_BIT 时调用 RepaintScaleLabel()；
 *             数据来自 scale_panel 的 fGetXScale()/fGetYScale()。
 *
 *  Created on: Apr 29, 2026
 *      Author: liuyu
 */
#include "scale_label.h"
#include "lcd.h"
#include "scale_panel.h"

//
// @作用：重绘缩放标签
// @说明：暗黄底块上分两行打印，单位分别是 s 和 V；数值由 LCD_PrintFloatSI 自动加 k/m 前缀。
//
/**
 * @brief 重绘缩放标签：显示当前每格的时间与电压。
 * @param 无
 * @retval 无
 * @note 由 LCD 任务调用；只读缩放状态。
 */
void RepaintScaleLabel(void)
{
	// 1. 暗黄色背景，坐标（187，6），宽60、高25，颜色#DAA400
	LCD_SetCursor(187, 6);
	LCD_SetBrush(0xDAA400);
	LCD_FillRect(60, 25);

	// 2. X轴向缩放比，坐标（195，18），颜色#000000
	// 通过缩放面板获取X轴向缩放比
	float xScale = fGetXScale();
	// 打印X轴向缩放比
	LCD_SetCursor(195, 18);
	LCD_SetPen(0x000000);
	LCD_PrintFloatSI(xScale, 5, "s");

	// 3. Y轴向缩放比，坐标（195，29），颜色#000000
	// 通过缩放面板获取Y轴向缩放比
	float yScale = fGetYScale();
	// 打印Y轴向缩放比
	LCD_SetCursor(195, 29);
	LCD_SetPen(0x000000);
	LCD_PrintFloatSI(yScale, 5, "V");
}
