/*
 * KEY4.h —— KEY4（PC0）按键接口
 *
 * 【文件作用】声明 KEY4 的扫描/初始化函数与全局按键对象。
 * 【所属层次】应用层输入模块（app/key）。
 */
#ifndef OSCILLOSCOPE_KEYS_KEY4_H
#define OSCILLOSCOPE_KEYS_KEY4_H
#include "key.h"
// 扫描一次 KEY4（10ms 周期调用）
void key4Scan(void);
// 初始化 KEY4 对象
void key4Init(void);
// KEY4 的全局实例
extern key_Handle Key4;
#endif
