/*
 * KEY2.h —— KEY2（PA8）按键接口
 *
 * 【文件作用】声明 KEY2 的扫描/初始化函数与全局按键对象。
 * 【所属层次】应用层输入模块（app/key）。
 */
#ifndef OSCILLOSCOPE_KEYS_KEY2_H
#define OSCILLOSCOPE_KEYS_KEY2_H
#include "key.h"
// 扫描一次 KEY2（10ms 周期调用）
void key2Scan(void);
// 初始化 KEY2 对象
void key2Init(void);
// KEY2 的全局实例
extern key_Handle Key2;
#endif