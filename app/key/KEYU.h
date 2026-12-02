/*
 * KEYU.h —— KEYU（PC13，"上"键）接口
 *
 * 【文件作用】声明 KEYU 的扫描/初始化函数与全局按键对象。
 * 【所属层次】应用层输入模块（app/key）。
 */
#ifndef OSCILLOSCOPE_KEYS_KEYU_H
#define OSCILLOSCOPE_KEYS_KEYU_H
#include "key.h"
// 扫描一次 KEYU（10ms 周期调用）
void keyUScan(void);
// 初始化 KEYU 对象
void keyUInit(void);
// KEYU 的全局实例
extern key_Handle KeyU;
#endif
