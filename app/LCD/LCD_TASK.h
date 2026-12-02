/*
 * LCD_TASK.h —— LCD 刷新任务与重绘事件位定义
 *
 * 【文件作用】声明 LCD 任务入口/事件组初始化，并定义"哪个部件需要重绘"的位掩码。
 * 【所属层次】应用 UI 基础层（app/LCD），向上服务 DmmAndGui 各面板。
 * 【调用关系】main.c 调用 vLCDEventGroupInit() 与创建 vLCDTask；
 *             各面板/按键回调通过 xEventGroupSetBits 置位请求重绘；
 *             LCD 任务在 xEventGroupWaitBits 返回后按位调用对应 Repaint 函数。
 */
#ifndef LCD_TASK_H
#define LCD_TASK_H

/**
 * @brief LCD 刷新任务：等待重绘事件位，按位调用各部件重绘函数。
 * @param pvParameters 未使用
 * @retval 无（永不返回）
 * @note 阻塞在 xEventGroupWaitBits 上，普通任务上下文。
 */
void vLCDTask(void *pvParameters);
/**
 * @brief 创建并初始化 LCD 重绘事件组（静态分配）。
 * @param 无
 * @retval 无
 * @note 必须在调度器启动前调用，保证 ADC 注入 ISR 首次置位时句柄已有效。
 */
void vLCDEventGroupInit(void);   // 调度器启动前静态创建 xEventLcd（消除 ISR 竞态）


/* 事件位定义：每个 bit 对应一个可独立重绘的 UI 部件。
 * 置位者：各面板状态变化处、ADC ISR；清位者：LCD 任务 WaitBits(pdTRUE) 自动清除。 */
#define PWR_LABLE_REPAINT_BIT       (EventBits_t)(0x01 << 0) // bit0，重绘稳压电源标签
#define DMM_LABLE_REPAINT_BIT       (EventBits_t)(0x01 << 1) // bit1，重绘万用表标签
#define GENERATOR_PANEL_REPAINT_BIT (EventBits_t)(0x01 << 2) // bit2，重绘信号发生器面板
#define RUNMODE_PANEL_REPAINT_BIT   (EventBits_t)(0x01 << 3) // bit3，重绘运行模式面板
#define SCALE_PANEL_REPAINT_BIT     (EventBits_t)(0x01 << 4) // bit4，重绘缩放面板
#define SCALE_LABEL_REPAINT_BIT     (EventBits_t)(0x01 << 5) // bit5，重绘缩放标签
#define CURSOR_PANEL_REPAINT_BIT    (EventBits_t)(0x01 << 6) // bit6，重绘游标面板
#define WAVEFORM_PANEL_REPAINT_BIT  (EventBits_t)(0x01 << 7) // bit7，重绘波形面板
#define CURSOR_LABEL_REPAINT_BIT    (EventBits_t)(0x01 << 8) // bit8，重绘游标标签
#define ALL_REPAINT_BITS (PWR_LABLE_REPAINT_BIT | DMM_LABLE_REPAINT_BIT | GENERATOR_PANEL_REPAINT_BIT \
		                | RUNMODE_PANEL_REPAINT_BIT | SCALE_PANEL_REPAINT_BIT | SCALE_LABEL_REPAINT_BIT \
                        | CURSOR_PANEL_REPAINT_BIT | WAVEFORM_PANEL_REPAINT_BIT | CURSOR_LABEL_REPAINT_BIT) // 所有用到的比特位
#endif