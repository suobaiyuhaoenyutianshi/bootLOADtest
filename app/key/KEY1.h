/*
 * KEY1.h —— KEY1（PC9）按键接口
 *
 * 【文件作用】声明 KEY1 的扫描/初始化函数与全局按键对象。
 * 【所属层次】应用层输入模块（app/key）。
 */
#ifndef OSCILLOSCOPE_KEYS_KEY1_H
#define OSCILLOSCOPE_KEYS_KEY1_H
#include "key.h"
// 扫描一次 KEY1（10ms 周期调用）
void key1Scan(void);
// 初始化 KEY1 对象
void key1Init(void);
// KEY1 的全局实例
extern key_Handle Key1;
#endif