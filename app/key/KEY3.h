/*
 * KEY3.h —— KEY3（PC15）按键接口
 *
 * 【文件作用】声明 KEY3 的扫描/初始化函数与全局按键对象。
 * 【所属层次】应用层输入模块（app/key）。
 */
#ifndef OSCILLOSCOPE_KEYS_KEY3_H
#define OSCILLOSCOPE_KEYS_KEY3_H
#include "key.h"
// 扫描一次 KEY3（10ms 周期调用）
void key3Scan(void);
// 初始化 KEY3 对象
void key3Init(void);
// KEY3 的全局实例
extern key_Handle Key3;
#endif