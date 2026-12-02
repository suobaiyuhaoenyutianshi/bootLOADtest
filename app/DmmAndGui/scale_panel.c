/*
 * scale_panel.c —— 缩放（时基/幅度）面板的 UI 状态与重绘
 *
 * 【文件作用】维护 X 轴时基挡位、Y 轴幅度挡位，按键调整后通知波形捕捉器改采样率，
 *             并把面板画到屏上。
 * 【所属层次】应用 UI 层（app/DmmAndGui）。
 * 【调用关系】KEY2 回调 vSelected_SCALE_panel；KEYU/KEYD 回调 vadjust_SCALE_panel(±1)；
 *             其它面板回调 vCancel_SCALE_panel；LCD 任务在 SCALE_PANEL_REPAINT_BIT 时
 *             调 vRepaint_SCALE_panel；波形/游标标签读取 fGetXScale/fGetYScale。
 * 【关键流程】改时基 → WaveCaptureSetSampleRate → 波形捕捉器重算 TIM3 与定时器。
 */
#include "scale_panel.h"
#include "main.h"
#include "LCD_TASK.h"
#include "lcd.h"
#include "waveFormCapture.h"
/* 光标位置：-1=未选中；0=X 轴缩放；1=Y 轴缩放。
 * 上面旧注释里的"未转中"应为"未选中"；写者仅有按键回调，读者为重绘函数。 */
int iSelectedIndex = -1; // 光标位置，负数表示未转中，0-x轴缩放比，1-y轴缩放比
// x轴缩放比
/* 当前 X 轴挡位下标（0~11）。默认 5 = 500µs/格，上电即可看到 ms 级信号。 */
static int16_t xScaleIndex = 5; // 当前挡位
/* X 轴每格代表的时间，单位 s；从 10µs/格到 50ms/格共 12 挡。 */
static const float xScales[] = { 10.0e-6f, 20.0e-6f, 50.0e-6f, 100.0e-6f, 200.0e-6f, 500.0e-6f, 1.0e-3f, 2.0e-3f, 5.0e-3f, 10.0e-3f, 20.0e-3f, 50.0e-3f};
static const uint16_t numOfXScales = sizeof(xScales) / sizeof(float); // 挡位总数

// y轴缩放比
/* 当前 Y 轴挡位下标（0~4）。默认 4 = 1V/格，与 ±2V 前端量程匹配。 */
static int16_t yScaleIndex = 4; // 当前挡位
/* Y 轴每格代表的电压，单位 V；50mV/格到 1V/格共 5 挡。 */
static const float yScales[] = { 50.0e-3f, 100.0e-3f, 200.0e-3f, 500.0e-3f, 1.0f };
static const uint16_t numOfYScales = sizeof(yScales) / sizeof(float); // 挡位总数
extern EventGroupHandle_t xEventLcd;
/**
 * @brief 取消选中缩放面板（光标消失），只改 UI 状态。
 * @param 无
 * @retval 无
 * @note 在按键消费者任务上下文调用；不改采样率、不影响正在采集的波形。
 */
void vCancel_SCALE_panel(void){
    if (iSelectedIndex>=0) {
        iSelectedIndex =-1;
    }
    xEventGroupSetBits(xEventLcd,SCALE_PANEL_REPAINT_BIT);
}
/**
 * @brief 选中缩放面板；已选中时在 X/Y 两个参数之间切换光标。
 * @param 无
 * @retval 无
 * @note 在按键消费者任务上下文调用。
 */
void vSelected_SCALE_panel(void){
    if (iSelectedIndex<0) {
        iSelectedIndex=0;
    }else {
        iSelectedIndex = ((iSelectedIndex+1)+2)%2;
        
    }
    xEventGroupSetBits(xEventLcd,SCALE_PANEL_REPAINT_BIT);
}
/**
 * @brief 按键调整缩放挡位：X 轴改时基并联动采样率，Y 轴只改显示幅度。
 * @param directNum 调整方向：+1（KEYU）或 -1（KEYD）
 * @retval 无
 * @note 在 KEYSLOW 任务上下文执行；X 轴调整会停/启 TIM3，属毫秒级操作。
 *       挡位用"加正偏移再取模"实现循环，避免负下标。
 */
void vadjust_SCALE_panel(int8_t directNum){
    if (iSelectedIndex<0) {
        return;
    }
    if (iSelectedIndex == 0) {
        xScaleIndex = (xScaleIndex + directNum +numOfXScales)%numOfXScales;

        // 时基挡位与采样率一一对应：1024 点铺满一屏(16 格)，fs = 1024/(16 × xScale)
        // 前 4 挡受 ADC 最高速度限制(约 500kHz)，统一用 ARR=143
        // PSC 全 0 表示定时器不分频（72MHz 直接计数）；
        // ARR 越大采样越慢：fs = 72MHz/(PSC+1)/(ARR+1)，与 xScales 各挡一一对应。
        static const uint16_t PSCs[] = {0,0,0,0,0,0,0,0,0,0,0,0};
        static const uint16_t ARRs[] = {143,143,143,143,225,561,1124,2251,5624,11249,22549,56249};
        WaveCaptureSetSampleRate(PSCs[xScaleIndex], ARRs[xScaleIndex]);
    }else {
        yScaleIndex = (yScaleIndex+directNum+numOfYScales)%numOfYScales;
    }

     xEventGroupSetBits(xEventLcd,SCALE_PANEL_REPAINT_BIT|SCALE_LABEL_REPAINT_BIT|WAVEFORM_PANEL_REPAINT_BIT|CURSOR_LABEL_REPAINT_BIT);
}
/**
 * @brief 把缩放面板画到屏上（由 LCD 任务在事件位置位时调用）。
 * @param 无
 * @retval 无
 * @note 只读 UI 状态；坐标基于 LCD 逻辑坐标（x 0~319，y 0~239）。
 */
void vRepaint_SCALE_panel(void){
    
	// 1. 标题栏，坐标（260, 67），宽60、高15，颜色#FF7BFF
	LCD_SetBrush(0xFF7BFF);
	LCD_SetCursor(260, 67);
	LCD_FillRect(60, 15);

	// 2. 标题文字，坐标（275, 80），颜色#000000
	LCD_SetPen(0x000000);
	LCD_SetCursor(275, 80);
	LCD_PrintString("Scale");

	// 3. 面板背景，坐标(260, 82)，宽60、高35，颜色#CCCCCC
	LCD_SetCursor(260, 82);
	LCD_SetBrush(0xCCCCCC);
	LCD_FillRect(60, 35);

	// 4. 绘制参数1，x
	if(iSelectedIndex == 0) // 参数X1被选中
	{
		// 绘制光标，(274, 89)，宽9，高11，#00ffff
		LCD_SetBrush(0x00FFFF);
		LCD_SetCursor(274, 89);
		LCD_FillRect(9, 11);
	}
	else
	{
		LCD_SetBrush(0xCCCCCC);
	}
	LCD_SetCursor(275, 98);
	LCD_PrintString("x");

	// 5. 绘制参数2，y
	if(iSelectedIndex == 1) // 参数X1被选中
	{
		// 绘制光标，(294, 89)，宽9，高11，#00ffff
		LCD_SetBrush(0x00FFFF);
		LCD_SetCursor(294, 89);
		LCD_FillRect(9, 11);
	}
	else
	{
		LCD_SetBrush(0xCCCCCC);
	}
	LCD_SetCursor(295, 98);
	LCD_PrintString("y");

}
//
// @作用：获取X轴向的缩放比
// @返回：当前 X 轴每格的时间，单位 s
// @说明：纯读取；由游标/波形标签在 LCD 任务中调用。
//
float fGetXScale(void)
{
	return xScales[xScaleIndex];
}

//
// @作用：获取Y轴向的缩放比
// @返回：当前 Y 轴每格的电压，单位 V
// @说明：纯读取；由游标/波形标签在 LCD 任务中调用。
//
float fGetYScale(void)
{
	return yScales[yScaleIndex];
}