/*
 * general_panel.h —— 信号发生器面板接口
 *
 * 【文件作用】定义波形形状枚举，并声明面板的取消/选中/重绘/调整接口。
 * 【所属层次】应用 UI 层（app/DmmAndGui）。
 * 【调用关系】按键回调负责选中/取消/调整；LCD 任务调用重绘；
 *             面板通过 vWaveGenSetShape/Frequency 通知信号发生器。
 */
#ifndef GUI_GENERAL_PANEL_H
#define  GUI_GENERAL_PANEL_H

#include <stdint.h>
//这些是按钮按发出的
//取消选中，放在其他按钮
typedef enum{
    WaveformShape_Off, // 关闭波形输出
	WaveformShape_Sin, // 正弦波
	WaveformShape_Triangle, // 三角波
	WaveformShape_Square, // 方波

} waveShap_t;
// 取消选中本面板
void vCancel_general_panel(void);
//选中 这两个放在本按钮
void vSelected_general_panel(void);
//重花（重绘）
void vRepaint_geneeral_panel(void);
//调整  放在key_down与up
void vadjust_general_panel(int8_t directNum);

#endif