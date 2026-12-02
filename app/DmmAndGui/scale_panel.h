/*
 * scale_panel.h —— 缩放面板接口
 *
 * 【文件作用】声明缩放面板的取消/选中/调整/重绘，以及 X/Y 缩放比查询。
 * 【所属层次】应用 UI 层（app/DmmAndGui）。
 * 【调用关系】按键回调负责选中/取消/调整；LCD 任务调用重绘；波形与标签读取缩放比。
 */
#ifndef GUI_SCALE_PANEL_PANEL_H
#define GUI_SCALE_PANEL_PANEL_H
#include <stdint.h>
void vCancel_SCALE_panel(void);
void vSelected_SCALE_panel(void);
void vadjust_SCALE_panel(int8_t directNum);
void vRepaint_SCALE_panel(void);
float fGetYScale(void);
float fGetXScale(void);
#endif