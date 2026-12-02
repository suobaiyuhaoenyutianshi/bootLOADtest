/*
 * KEYD.h —— KEYD（PC14，"下"键）接口
 *
 * 【文件作用】声明 KEYD 的扫描/初始化函数与全局按键对象。
 * 【所属层次】应用层输入模块（app/key）。
 */
#ifndef OSCILLOSCOPE_KEYS_KEYD_H
#define OSCILLOSCOPE_KEYS_KEYD_H
#include "key.h"
// 扫描一次 KEYD（10ms 周期调用）
void keyDScan(void);
// 初始化 KEYD 对象
void keyDInit(void);
// KEYD 的全局实例
extern key_Handle KeyD;
#endif