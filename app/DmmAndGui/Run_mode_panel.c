/*
 * Run_mode_panel.c —— 运行模式（Run Mode）面板
 *
 * 【文件作用】维护"连续运行 / 单次触发"两种模式，并把当前模式画到屏上。
 * 【所属层次】应用 UI 层（app/DmmAndGui）。
 * 【调用关系】KEY1 回调 vSelected_RUN_mode_panel；其它面板切换时 vCancel_RUN_mode_panel；
 *             KEYU/KEYD 回调 vadjust_RUN_mode_panel(±1)；
 *             LCD 任务在 RUNMODE_PANEL_REPAINT_BIT 时调 vRepaint_RUN_mode_panel。
 * 【说明】当前模式只用于 UI 显示，尚未接入波形捕捉器的触发策略。
 */
#include "Run_mode_panel.h"
#include "main.h"
#include "LCD_TASK.h"
#include "lcd.h"
#include <stdint.h>
#include <sys/_intsup.h>
extern EventGroupHandle_t xEventLcd;
/* 光标：-1=未选中，0=选中唯一的"运行模式"参数。任务上下文读写，无需 volatile。 */
//光标 小于0没选中 0选中只有一个参数
static int8_t isCursor = -1;
/* 运行模式：0=Running（连续刷新），1=One-Shot（单次）。由 vadjust 修改、vRepaint 读取。 */
static uint8_t ucRUN_MODE_place =0 ;



/**
 * @brief 取消选中运行模式面板。
 * @param 无
 * @retval 无
 * @note 只改光标并请求重绘。
 */
void vCancel_RUN_mode_panel(void){
    isCursor = -1;

    xEventGroupSetBits(xEventLcd,RUNMODE_PANEL_REPAINT_BIT);

}

/**
 * @brief 选中运行模式面板；已选中时不切换（只有一个参数）。
 * @param 无
 * @retval 无
 * @note 仅在首次选中时置重绘位，避免重复刷新。
 */
void vSelected_RUN_mode_panel(void){
    if (isCursor<0) {
        isCursor =0;
        xEventGroupSetBits(xEventLcd,RUNMODE_PANEL_REPAINT_BIT);
    }
}

/**
 * @brief 把运行模式面板画到屏上。
 * @param 无
 * @retval 无
 * @note 由 LCD 任务调用；根据 ucRUN_MODE_place 选择显示 "Running"/"One-Shot"。
 */
void vRepaint_RUN_mode_panel(void){

    // 1. 标题栏，坐标（260，8），宽60、高15，颜色#FF7BFF
	LCD_SetBrush(0xFF7BFF);
	LCD_SetCursor(260,8);
	LCD_FillRect(60, 15);

	// 2. 标题文字，坐标（262, 21），颜色#000000
	LCD_SetPen(0x000000);
	LCD_SetCursor(262,21);
	LCD_PrintString("Run Mode");

	// 3. 面板背景，坐标(260, 23)，宽60、高35，颜色#CCCCCC
	LCD_SetCursor(260, 23);
	LCD_SetBrush(0xCCCCCC);
	LCD_FillRect(60, 35);

	// 4. 光标,(264,34)，宽51，高11，颜色#00FFFF
	if(isCursor == 0)
	{
		LCD_SetBrush(0x00ffff);
		LCD_SetCursor(262,34);
		LCD_FillRect(51, 11);
	}

	// 5. 参数1（运行模式），坐标（265, 43）
	LCD_SetCursor(265, 43);

	if(isCursor == 0)
	{
		LCD_SetBrush(0x00ffff); // 被选中时，文字使用天蓝色背景
	}
	else
	{
		LCD_SetBrush(0xCCCCCC); // 未被选中，文字使用浅灰色背景
	}

	if(ucRUN_MODE_place== 0)
	{
		LCD_PrintString("Running");
	}
	else
	{
		LCD_PrintString("One-Shot");
	}


}

/**
 * @brief 切换运行模式（KEYU/KEYD 共用）。
 * @param directNum +1 或 -1，仅用于触发切换
 * @retval 无
 * @note 未选中时直接返回；(+2)%2 保证结果落在 0/1 且不会因负数取模出错。
 */
void vadjust_RUN_mode_panel(int8_t directNum){
    if (isCursor<0) {
        return;
    }
    ucRUN_MODE_place =(ucRUN_MODE_place+directNum +2 )%2;
      xEventGroupSetBits(xEventLcd,RUNMODE_PANEL_REPAINT_BIT);


}