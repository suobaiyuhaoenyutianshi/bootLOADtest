/*
 * cursor_panel.c —— 游标（Cursor）面板的 UI 状态与重绘
 *
 * 【文件作用】维护四个游标参数（x1/x2/y1/y2 的百分比位置），响应选中/取消/调整，
 *             并把面板画到屏上；百分比值供波形面板与游标标签换算实际坐标。
 * 【所属层次】应用 UI 层（app/DmmAndGui）。
 * 【调用关系】KEY3 回调 SelectCursorPanel；各面板切换时 DeselectCursorPanel；
 *             KEYU/KEYD 回调 AdjustCursorPanel(±1)；LCD 任务在
 *             CURSOR_PANEL_REPAINT_BIT 时调 RepaintCursorPanel；
 *             waveform_panel/cursor_label 通过 GetCursorXxPct() 读取。
 * 【坐标系】x1/x2 为 0~100%（横轴 0~满屏），y1/y2 为 -100~+100%（纵轴相对零点）。
 */
#include "FreeRTOS.h"
#include "event_groups.h"
#include "lcd.h"
#include "lcd_task.h"
extern EventGroupHandle_t xEventLcd;
/* 光标位置：-1=未选中，0=x1，1=x2，2=y1，3=y2。由按键任务写、LCD 任务读。 */
static int cursorPos = -1; // 光标位置，负数表示未选中，0表示第1个参数，1表示第2个参数，....
/* 游标位置（百分比，int8_t 足够表示 -100~+100）。写者：AdjustCursorPanel；
 * 读者：波形面板、游标标签；均为任务上下文访问，无需 volatile。 */
static int8_t cursor_x1_pct = 0; // 游标x1的当前位置，以百分比表示，范围0%~100%
static int8_t cursor_x2_pct = 0; // 游标x2的当前位置，以百分比表示，范围0%~100%
static int8_t cursor_y1_pct = 0; // 游标y1的当前位置，以百分比表示，范围-100%~+100%
static int8_t cursor_y2_pct = 0; // 游标y2的当前位置，以百分比表示，范围-100%~+100%

// @作用：重绘游标面板
/**
 * @brief 把游标面板画到屏上，并按当前选中项高亮对应参数。
 * @param 无
 * @retval 无
 * @note 由 LCD 任务调用；只读 cursorPos，不修改任何状态。
 */
void RepaintCursorPanel(void)
{
	// 1. 洋红色标题栏，坐标（260，127），宽60、高15，颜色#FF7BFF
	LCD_SetBrush(0xFF7BFF);
	LCD_SetCursor(260, 127);
	LCD_FillRect(60, 15);

	// 2. 标题文字，坐标（272，140），颜色#000000
	LCD_SetPen(0x000000);
	LCD_SetCursor(272, 140);
	LCD_PrintString("Cursor");

	// 3. 浅灰色面板，坐标（260，142），宽60，高35，颜色#CCCCCC
	LCD_SetCursor(260, 142);
	LCD_SetBrush(0xCCCCCC);
	LCD_FillRect(60, 35);

	// 4. 参数1，游标x1，坐标（272，158）
	if(cursorPos == 0) // 参数X1被选中
	{
		// 绘制光标（271，148），宽16、高10
		LCD_SetBrush(0x00FFFF);
		LCD_SetCursor(271, 148);
		LCD_FillRect(16, 10);
	}
	else
	{
		LCD_SetBrush(0xCCCCCC);
	}
	LCD_SetCursor(272, 158);
	LCD_PrintString("x1");

	// 5. 参数2，游标x2，坐标（293，158）
	if(cursorPos == 1) // 参数X2被选中
	{
		// 绘制光标（292，148），宽16、高10
		LCD_SetBrush(0x00FFFF);
		LCD_SetCursor(292, 148);
		LCD_FillRect(16, 10);
	}
	else
	{
		LCD_SetBrush(0xCCCCCC);
	}
	LCD_SetCursor(293, 158);
	LCD_PrintString("x2");

	// 6. 参数3，游标y1，坐标（272，171）
	if(cursorPos == 2) // 参数y1被选中
	{
		// 绘制光标（271，161），宽16、高10
		LCD_SetBrush(0x00FFFF);
		LCD_SetCursor(271, 161);
		LCD_FillRect(16, 10);
	}
	else
	{
		LCD_SetBrush(0xCCCCCC);
	}
	LCD_SetCursor(272, 171);
	LCD_PrintString("y1");

	// 7. 参数4，游标y2，坐标（293，171）
	if(cursorPos == 3) // 参数y2被选中
	{
		// 绘制光标（292，161），宽16、高10
		LCD_SetBrush(0x00FFFF);
		LCD_SetCursor(292, 161);
		LCD_FillRect(16, 10);
	}
	else
	{
		LCD_SetBrush(0xCCCCCC);
	}
	LCD_SetCursor(293, 171);
	LCD_PrintString("y2");
}

// @作用：选中游标面板
/**
 * @brief 选中游标面板；已选中时在 x1→x2→y1→y2 之间循环切换光标。
 * @param 无
 * @retval 无
 * @note 在按键消费者任务上下文调用；+4 偏移用于配合取模避免负下标。
 */
void SelectCursorPanel(void)
{
	if(cursorPos < 0) // 未选中状态，按钮按下后光标选中第一个参数
	{
		cursorPos = 0;
	}
	else // 已经选中，光标在参数之间切换
	{
		cursorPos = (cursorPos + 1 + 4) % 4;
	}

	

	// 通过设置事件组的比特位，来触发信号发生器面板重绘
	xEventGroupSetBits(xEventLcd, CURSOR_PANEL_REPAINT_BIT);
}

// @作用：取消选中游标面板
/**
 * @brief 取消选中游标面板（光标消失），只改 UI 状态。
 * @param 无
 * @retval 无
 * @note 已处于未选中时不做任何事，也不重复置重绘位。
 */
void DeselectCursorPanel(void)
{
	if(cursorPos >= 0)
	{
		// 1. 将变量iSelectedIndex的值设置为负数，表示取消选中
		cursorPos = -1;

		

		// 2. 通过设置事件组的比特位，来触发信号发生器面板重绘
		xEventGroupSetBits(xEventLcd, CURSOR_PANEL_REPAINT_BIT);
	}
}

// @作用：调整参数
// @参数：iDirection - 调整方向。+1 - 向上，对应KEY_UP，-1 - 向下，对应KEY_DOWN
/**
 * @brief 调整当前选中游标的百分比位置，并夹紧到有效范围。
 * @param iDirection +1=向上/增加，-1=向下/减少
 * @retval 无
 * @note 在 KEYSLOW 任务上下文执行；x 轴参数方向取反（_pct -= iDirection），
 *       使"上"键在屏幕上表现为向右/向左符合操作直觉。
 */
void AdjustCursorPanel(int iDirection)
{
	if(cursorPos < 0) return; // 光标未选中，不做任何操作

	// 1. 如果参数1被选中 cursor_x1
	if(cursorPos == 0)
	{
		cursor_x1_pct -= iDirection;

		if(cursor_x1_pct > 100) cursor_x1_pct = 100;
		if(cursor_x1_pct < 0) cursor_x1_pct = 0;
	}

	// 2. 如果参数2被选中 cursor_x2
	if(cursorPos == 1)
	{
		cursor_x2_pct -= iDirection;

		if(cursor_x2_pct > 100) cursor_x2_pct = 100;
		if(cursor_x2_pct < 0) cursor_x2_pct = 0;
	}

	// 3. 如果参数3被选中 cursor_y1
	if(cursorPos == 2)
	{
		cursor_y1_pct += iDirection;

		if(cursor_y1_pct > 100) cursor_y1_pct = 100;
		if(cursor_y1_pct < -100) cursor_y1_pct = -100;
	}

	// 4. 如果参数4被选中 cursor_y2
	if(cursorPos == 3)
	{
		cursor_y2_pct += iDirection;

		if(cursor_y2_pct > 100) cursor_y2_pct = 100;
		if(cursor_y2_pct < -100) cursor_y2_pct = -100;
	}

	// 5. 通过设置事件组的比特位，来触发游标面板重绘
	
	xEventGroupSetBits(xEventLcd, CURSOR_PANEL_REPAINT_BIT | WAVEFORM_PANEL_REPAINT_BIT | CURSOR_LABEL_REPAINT_BIT);
}

// 获取游标X1的百分比
/**
 * @brief 读取游标 X1 的百分比位置。
 * @param 无
 * @retval 0~100 的百分比
 */
int8_t GetCursorX1Pct(void)
{
	return cursor_x1_pct;
}

// 获取游标X2的百分比
/**
 * @brief 读取游标 X2 的百分比位置。
 * @param 无
 * @retval 0~100 的百分比
 */
int8_t GetCursorX2Pct(void)
{
	return cursor_x2_pct;
}

// 获取游标Y1的百分比
/**
 * @brief 读取游标 Y1 的百分比位置。
 * @param 无
 * @retval -100~+100 的百分比
 */
int8_t GetCursorY1Pct(void)
{
	return cursor_y1_pct;
}

// 获取游标Y2的百分比
/**
 * @brief 读取游标 Y2 的百分比位置。
 * @param 无
 * @retval -100~+100 的百分比
 */
int8_t GetCursorY2Pct(void)
{
	return cursor_y2_pct;
}
