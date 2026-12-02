/*
 * Run_mode_panel.h —— 运行模式面板接口
 *
 * 【文件作用】声明运行模式面板的取消/选中/调整/重绘。
 * 【所属层次】应用 UI 层（app/DmmAndGui）。
 */
#ifndef GUI_RUN_MODE_PANEL_H
#define GUI_RUN_MODE_PANEL_H

#include <stdint.h>
//取消
//选中
//调整
//重画
void vCancel_RUN_mode_panel(void);
void vSelected_RUN_mode_panel(void);
void vadjust_RUN_mode_panel(int8_t directNum);
void vRepaint_RUN_mode_panel(void);
#endif