/*
 * LCD_TASK.c —— ST7789 LCD 刷新任务
 *
 * 【文件作用】初始化屏幕，并在事件组置位时按位重绘各 UI 部件；
 *             同时用 DWT 统计 SPI 传输与任务处理耗时，供内存监控打印。
 * 【所属层次】应用 UI 基础层（app/LCD），下层是 SPI1+DMA1_Channel3，上层是各面板。
 * 【调用关系】main.c → vLCDEventGroupInit()/创建 vLCDTask；
 *             LCD 任务 → PrvSendCommand/PrvSendData → HAL_SPI；
 *             SPI 完成中断 → HAL_SPI_TxCpltCallback → 释放 xSemForDMa。
 * 【关键流程】等事件位 → 逐部件重绘 → SPI DMA 发像素 + 信号量等待完成 → 记录耗时。
 */
#include "LCD_TASK.h"
#include "Run_mode_panel.h"

#include "main.h"
#include "lcd.h"
#include "cursor_label.h"
#include "portmacro.h"
#include "projdefs.h"
#include <stdint.h>
#include "label_pwr.h"
#include "label_dmm.h" 
#include "general_panel.h" 
#include "cursor_panel.h"
#include "scale_panel.h"
#include "scale_label.h"
#include "Run_mode_panel.h"
#include "waveform_panel.h"
//extern const uint16_t image1[160 * 120];
//extern const uint16_t image2[160 * 120];
/* SPI 数据 DMA 完成信号量：HAL_SPI_TxCpltCallback 在中断里 Give，
 * PrvSendData 在任务里 Take，用于把"异步 DMA"包装成同步等待。
 * 创建于 vLCDTask 启动时，此后只使用、不再改句柄。 */
static SemaphoreHandle_t xSemForDMa;

// LCD/SPI 调试统计：DWT 周期数，72 cycle = 1 us @72 MHz
/* 以下统计量写者：LCD 任务或 SPI 中断；读者：内存监控任务/调试器。
 * 跨任务读取，用 volatile 防止被优化或缓存，保证读到实时值。 */
volatile uint32_t g_lcdSpiErrCount = 0;       // SPI 启动失败/超时次数
volatile uint32_t g_lcdSpiLastCycles = 0;     // 最近一次数据 DMA 的墙钟耗时
volatile uint32_t g_lcdSpiMaxCycles = 0;      // 数据 DMA 最大耗时（含超时）
volatile uint32_t g_lcdTaskLastCycles = 0;    // 最近一次 LCD 任务处理事件组的耗时
volatile uint32_t g_lcdTaskMaxCycles = 0;     // LCD 任务处理事件组的最大耗时
volatile uint32_t g_lcdWaveformFrames = 0;    // 波形面板重绘次数
static void PrvSendCommand(uint8_t pData);
static void PrvSendData(uint8_t* pData,uint16_t size);
static void prvShowImage(uint16_t* image);
static void Reset(void);
/* LCD 重绘事件组句柄：vLCDEventGroupInit 创建，各面板/ISR 置位，LCD 任务等待。
 * 句柄在调度器启动前写入，之后只读。 */
EventGroupHandle_t xEventLcd;
/* 静态事件组缓冲：避免动态分配，且能在调度器启动前创建；
 * ADC 注入 ISR 可能在 LCD 任务首次运行前就置位，必须有它就绪。 */
static StaticEventGroup_t xEventLcdBuffer;   // 静态事件组缓冲：在调度器启动前创建，防止 ADC 注入 ISR 提前使用 NULL

/**
 * @brief 在调度器启动前完成事件组创建。
 * @param 无
 * @retval 无
 * @note 消除"注入中断先于 LCD 任务运行"的竞态；只能调用一次。
 */
// @作用：在调度器启动前完成事件组创建，消除"注入中断先于 LCD 任务运行"的竞态
void vLCDEventGroupInit(void){
	
    xEventLcd = xEventGroupCreateStatic(&xEventLcdBuffer);
}
//LCD屏共有320行，240列
/* 保留作全屏清屏示例，当前调用处已被注释；显式标记 unused 以免 -Wall 报警 */
/**
 * @brief 全屏清黑（保留示例）：发送 0x2A/0x2B 窗口命令后连续填充黑色。
 * @param 无
 * @retval 无
 * @note 当前未被调用；一次 2400 像素 × 32 次覆盖 76800 像素。
 */
__attribute__((unused))
static void ClearScreen(void)
{
	
    // 240 像素宽 × 10 行 × 2 字节 = 4800 字节，静态分配
    static const uint8_t blackBuf[240 * 10 * 2] = {0};

    // 全屏窗口：列 0~239，行 0~319
   PrvSendCommand(0x2a);
    PrvSendData((uint8_t[]){0x00, 0x00, 0x00, 0xEF}, 4);

    PrvSendCommand(0x2b);
    PrvSendData((uint8_t[]){0x00, 0x00, 0x01, 0x3F}, 4);

    PrvSendCommand(0x2C);


    // 240×320 像素 = 76800 像素，每次发 2400 像素，共 32 次
    // 32 = 76800/2400，最后一块正好对齐，不会越界
    for(int i = 0; i < 32; i++)
    {
        PrvSendData((uint8_t *)blackBuf, sizeof(blackBuf));
    }
}




/**
 * @brief 控制屏幕背光。
 * @param On 0=熄灭，非 0=点亮
 * @retval 无
 * @note 直接操作 GPIO，可在任务上下文调用；不涉及 SPI。
 */
static void BackLightControl(uint8_t On)
{
	if(On != 0)
	{
		HAL_GPIO_WritePin(LCD_BL_GPIO_Port, LCD_BL_Pin, GPIO_PIN_SET);
	}
	else
	{
		HAL_GPIO_WritePin(LCD_BL_GPIO_Port, LCD_BL_Pin, GPIO_PIN_RESET);
	}

}
/**
 * @brief 硬件复位屏幕：拉低 RST 1ms 再拉高，等待 125ms 让控制器完成上电初始化。
 * @param 无
 * @retval 无
 * @note 使用 vTaskDelay，阻塞约 126ms，只能在任务上下文调用。
 */
static void Reset(void){
	HAL_GPIO_WritePin(lcdRtS_GPIO_Port,lcdRtS_Pin,GPIO_PIN_RESET);
	vTaskDelay(pdMS_TO_TICKS(1));
	HAL_GPIO_WritePin(lcdRtS_GPIO_Port,lcdRtS_Pin,GPIO_PIN_SET);
	vTaskDelay(pdMS_TO_TICKS(125));

}
/**
 * @brief 向 LCD 发送一个命令字节（查询式 SPI，非 DMA）。
 * @param pData 命令码
 * @retval 无
 * @note 任务上下文；超时 10ms，SPI 异常时 Abort 并计数，避免任务被永久挂住。
 */
static void PrvSendCommand(uint8_t pData){
	
	// 切换到命令模式
	HAL_GPIO_WritePin(LCD_RS_GPIO_Port,LCD_RS_Pin,GPIO_PIN_RESET);
	//选择从机
	HAL_GPIO_WritePin(LCD_NSS_GPIO_Port,LCD_NSS_Pin,GPIO_PIN_RESET);
	if(HAL_SPI_Transmit(&hspi1,&pData,1,pdMS_TO_TICKS(10)) != HAL_OK)
	{
		// 单字节命令也加超时：SPI 卡死时不要把 LCD 任务永久挂住
		g_lcdSpiErrCount++;
		(void)HAL_SPI_Abort(&hspi1);
	}
	//取消选中
	HAL_GPIO_WritePin(LCD_NSS_GPIO_Port,LCD_NSS_Pin,GPIO_PIN_SET);

}
/**
 * @brief 以 DMA 方式发送一段像素/参数数据，并等待发送完成。
 * @param pData 数据首地址（调用期间必须保持有效）
 * @param size  数据字节数
 * @retval 无
 * @note 任务上下文；用 xSemForDMa 同步 DMA 完成，超时 100ms 后 Abort 并计数。
 *        进入前先清掉可能残留的信号量，防止误判为本次完成。
 */
static void PrvSendData(uint8_t* pData,uint16_t size){
	uint32_t ulT0 = DWT->CYCCNT;

	// 清掉上一次可能残留的信号量，避免 DMA 还没完成就提前释放 CS
	(void)xSemaphoreTake(xSemForDMa, 0);

	// 切换到数据模式
	HAL_GPIO_WritePin(LCD_RS_GPIO_Port,LCD_RS_Pin,GPIO_PIN_SET);
	//选择从机
	HAL_GPIO_WritePin(LCD_NSS_GPIO_Port,LCD_NSS_Pin,GPIO_PIN_RESET);

	if(HAL_SPI_Transmit_DMA(&hspi1,pData,size) != HAL_OK)
	{
		// 启动 DMA 失败（例如 SPI 还 BUSY）：Abort，丢掉这一帧
		g_lcdSpiErrCount++;
		(void)HAL_SPI_Abort(&hspi1);
		goto done;
	}

	if(xSemaphoreTake(xSemForDMa,pdMS_TO_TICKS(100)) != pdTRUE)
	{
		// DMA 完成中断没来：Abort 并清掉可能迟到的信号量，下一帧重新来
		g_lcdSpiErrCount++;
		(void)HAL_SPI_Abort(&hspi1);
		(void)xSemaphoreTake(xSemForDMa, 0);
	}

done:
	g_lcdSpiLastCycles = DWT->CYCCNT - ulT0;
	if(g_lcdSpiLastCycles > g_lcdSpiMaxCycles)
	{
		g_lcdSpiMaxCycles = g_lcdSpiLastCycles;
	}

	//取消选中
	HAL_GPIO_WritePin(LCD_NSS_GPIO_Port,LCD_NSS_Pin,GPIO_PIN_SET);

}

/**
 * @brief LCD 任务主体：初始化屏幕后进入"等事件位 → 重绘对应部件"的循环。
 * @param pvParameters 未使用
 * @retval 无（永不返回）
 * @note 普通任务上下文；所有绘制与 SPI 等待都在本任务完成，不能放到中断。
 */
void vLCDTask(void *pvParameters)
{
	//事件组已在调度器启动前由 vLCDEventGroupInit() 静态创建，这里不再重复创建
	LCD_InitTypeDef lcdInstruct ={0};
	xSemForDMa = xSemaphoreCreateBinary();
	(void) pvParameters;
	BackLightControl(1);
	/*Reset();
	PrvSendCommand(0x11);
	vTaskDelay(pdMS_TO_TICKS(125)); // 等待125ms，保证已经苏醒
// 2. 0x3a 0x55 设置颜色传输格式为RGB656
	PrvSendCommand(0x3a);
	PrvSendData((uint8_t[]){0x55}, 1);
// 3. 0x20 关闭反向显示
	PrvSendCommand(0x20);
// 4. 0x29 开启屏幕显示
	PrvSendCommand(0x29); 
	ClearScreen();*/
		lcdInstruct.send_command_callback = PrvSendCommand;
	lcdInstruct.send_data_callback = PrvSendData;
	lcdInstruct.reset_callback = Reset;
	LCD_Clear();
	LCD_Init(&lcdInstruct);
	// 0x20=关闭显示反色；缺少它会导致颜色全反，故保留且不可删
	lcdInstruct.send_command_callback(0x20);//不能删
	LCD_SetBrush(0xFFFFFF); // 白色背景
	// 开机后的第一次，所有部件都需要重绘
	xEventGroupSetBits(xEventLcd, ALL_REPAINT_BITS);
	LCD_Clear(); // 清屏
	//LCD_SetPen(0x00ff00); // 绿色字
	//LCD_SetCursor(120, 120);
	//LCD_PrintString("Hello world");
	for(;;)
	{	// testLcd++;
		EventBits_t allKeys;
		allKeys = xEventGroupWaitBits(xEventLcd,ALL_REPAINT_BITS,pdTRUE,pdFALSE,portMAX_DELAY);
		uint32_t ulT0 = DWT->CYCCNT;
		//vTaskDelay(pdMS_TO_TICKS(10));
			/*prvShowImage(image1);
		vTaskDelay(pdMS_TO_TICKS(200));
		prvShowImage(image2);
		vTaskDelay(pdMS_TO_TICKS(200));*/
		/*LCD_SetCursor(80, 60);
    LCD_DrawBitmap(160, 120, (const uint8_t *)image1);
    vTaskDelay(pdMS_TO_TICKS(200));

    LCD_SetCursor(80, 60);
    LCD_DrawBitmap(160, 120, (const uint8_t *)image2);
    vTaskDelay(pdMS_TO_TICKS(200));
	*/
	  
		if (PWR_LABLE_REPAINT_BIT&allKeys) {
			PwrLabel_Repaint();
		}
		if(DMM_LABLE_REPAINT_BIT & allKeys){
			DMMLabel_Repaint();
		}
		if (GENERATOR_PANEL_REPAINT_BIT&allKeys) {
			vRepaint_geneeral_panel();
		}
		if (RUNMODE_PANEL_REPAINT_BIT&allKeys) {
			vRepaint_RUN_mode_panel();
		}
		if (CURSOR_PANEL_REPAINT_BIT &allKeys) {
			RepaintCursorPanel();
		}
		if (CURSOR_LABEL_REPAINT_BIT &allKeys) {
			RepaintCursorLabel();
		}
		if (SCALE_LABEL_REPAINT_BIT & allKeys) {
			RepaintScaleLabel();
		}
		if (SCALE_PANEL_REPAINT_BIT & allKeys) {
			vRepaint_SCALE_panel();
		}
		if( allKeys& WAVEFORM_PANEL_REPAINT_BIT)
		{
			RepaintWaveformPanel(); // 重绘波形面板
			g_lcdWaveformFrames++;
		}

		g_lcdTaskLastCycles = DWT->CYCCNT - ulT0;
		if(g_lcdTaskLastCycles > g_lcdTaskMaxCycles)
		{
			g_lcdTaskMaxCycles = g_lcdTaskLastCycles;
		}

	}
}




/**
 * @brief SPI1 DMA 发送完成回调（中断上下文）：释放 xSemForDMa。
 * @param hspi 触发回调的 SPI 句柄
 * @retval 无
 * @note 只处理 SPI1；优先级 5 在 FreeRTOS 可管理范围内，可安全调用 FromISR。
 */
void HAL_SPI_TxCpltCallback(SPI_HandleTypeDef *hspi)
{
	if(hspi->Instance == SPI1)
	{
		BaseType_t xHigherPriorityTaskWoken = pdFALSE;

		xSemaphoreGiveFromISR(xSemForDMa, &xHigherPriorityTaskWoken);

		portYIELD_FROM_ISR(xHigherPriorityTaskWoken);
	}
}
/* 保留作图片显示示例，当前调用处已被注释；显式标记 unused 以免 -Wall 报警 */
/**
 * @brief 在指定窗口显示一张 160×120 RGB565 图片（保留示例）。
 * @param image 图片数据首地址（uint16 像素数组）
 * @retval 无
 * @note 当前未被调用；窗口列 60~179、行 80~239，共 160×120 像素。
 */
__attribute__((unused))
static void prvShowImage(uint16_t* image)
{
	// 设置图像的显示范围
	// 列：40 ~ 199 => 0x28 ~ 0xC7（宽度 160）从80行道239行
    PrvSendCommand(0x2a);
   PrvSendData((uint8_t[]){0x00, 0x3C, 0x00, 0xB3}, 4);

    // 行：100 ~ 219 => 0x64 ~ 0xDB（高度 120）
    PrvSendCommand(0x2b);
     PrvSendData((uint8_t[]){0x00, 0x50, 0x00, 0xEF}, 4);
    PrvSendCommand(0x2C);
    PrvSendData((uint8_t *)image, 160 * 120 * 2);
}
