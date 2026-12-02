/*
 * cursor_label.c —— 游标读数标签
 *
 * 【文件作用】把游标百分比位置换算成实际时间/电压，并连同 ΔX/ΔY 一起显示到屏上。
 * 【所属层次】应用 UI 层（app/DmmAndGui）。
 * 【调用关系】LCD 任务在 CURSOR_LABEL_REPAINT_BIT 时调用 RepaintCursorLabel()；
 *             本文件读取 cursor_panel 的百分比与 scale_panel 的缩放比，
 *             调用 lcd.c 的 LCD_GetXCursorValue/LCD_GetYCursorValue 做换算。
 *
 *  Created on: May 1, 2026
 *      Author: liuyu
 */

#include "cursor_label.h"
#include "lcd.h"
#include "scale_panel.h"
#include "cursor_panel.h"

// @作用：重绘游标标签
/**
 * @brief 重绘游标标签：显示 X1/X2/Y1/Y2 的实际值及 ΔX、ΔY。
 * @param 无
 * @retval 无
 * @note 由 LCD 任务调用；只读状态，绘制坐标均为 LCD 逻辑坐标。
 */
void RepaintCursorLabel(void)
{
	float xScale = fGetXScale(); // X轴向缩放比
	float yScale = fGetYScale(); // Y轴向缩放比
	int8_t cursorX1Pct = GetCursorX1Pct(); // 游标X1的百分比值
	int8_t cursorX2Pct = GetCursorX2Pct(); // 游标X2的百分比值
	int8_t cursorY1Pct = GetCursorY1Pct(); // 游标Y1的百分比值
	int8_t cursorY2Pct = GetCursorY2Pct(); // 游标Y2的百分比值
	float cursorX1 = LCD_GetXCursorValue(cursorX1Pct, xScale); // 游标X1的值，单位s
	float cursorX2 = LCD_GetXCursorValue(cursorX2Pct, xScale); // 游标X2的值，单位s
	float cursorY1 = LCD_GetYCursorValue(cursorY1Pct, yScale); // 游标Y1的值，单位V
	float cursorY2 = LCD_GetYCursorValue(cursorY2Pct, yScale); // 游标Y2的值，单位V
	float deltaX = cursorX2 - cursorX1; // 游标X的差值
	float deltaY = cursorY2 - cursorY1; // 游标Y的差值

	// 1. 天蓝色背景，（8，6），宽174、高10，颜色#7BFFFF
	LCD_SetCursor(8, 6);
	LCD_SetBrush(0x7BFFFF);
	LCD_FillRect(174, 10);

	// 2. 游标X1，（13，15）
	LCD_SetCursor(13,15);
	LCD_PrintString("X1:");
	LCD_PrintFloatSI(cursorX1, 5, "s");

	// 3. 游标Y1，（99，15）
	LCD_SetCursor(99, 15);
	LCD_PrintString("Y1:");
	LCD_PrintFloatSI(cursorY1, 5, "V");

	// 4. 洋红色背景，（8，21），宽174、高10，颜色#FF7BFF
	LCD_SetCursor(8, 21);
	LCD_SetBrush(0xFF7BFF);
	LCD_FillRect(174, 10);

	// 5. 游标X2，（13，30）
	LCD_SetCursor(13,30);
	LCD_PrintString("X2:");
	LCD_PrintFloatSI(cursorX2, 5, "s");

	// 6. 游标Y2，（99，30）
	LCD_SetCursor(99, 30);
	LCD_PrintString("Y2:");
	LCD_PrintFloatSI(cursorY2, 5, "V");

	// 7. 白色背景，（8，32），宽174、高10，颜色#FFFFFF
	LCD_SetCursor(8,32);
	LCD_SetBrush(0xFFFFFF);
	LCD_FillRect(174, 10);

	// 8. ΔX，（8，42）
	LCD_SetCursor(8, 42);
	LCD_PrintFloatSI(deltaX, 5, "s");

	// 9. ΔY，（120，42）
	LCD_SetCursor(120, 42);
	LCD_PrintFloatSI(deltaY, 5, "V");
}
