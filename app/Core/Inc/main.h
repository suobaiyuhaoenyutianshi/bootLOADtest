/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.h
  * @brief          : Header for main.c file.
  *                   This file contains the common defines of the application.
  *
  * 【文件作用】应用的公共定义：FreeRTOS 头文件、HAL 句柄导出、板级引脚宏。
  * 【所属层次】应用层公共头（app/Core/Inc），被几乎所有业务/驱动源文件包含。
  * 【说明】引脚宏由 CubeMX 生成，是 key/LCD/DMM/信号发生器等模块访问 GPIO 的
  *         唯一入口；改动引脚必须同步 .ioc，避免下次重新生成被覆盖。
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */

/* Define to prevent recursive inclusion -------------------------------------*/
#ifndef __MAIN_H
#define __MAIN_H

#ifdef __cplusplus
extern "C" {
#endif

/* Includes ------------------------------------------------------------------*/
#include "stm32f1xx_hal.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include "FreeRTOS.h"          // 必须是最先被包含的 FreeRTOS 头文件
#include "task.h"              // 如果需要任务
#include "timers.h"            // 然后才是其他组件
#include "event_groups.h"      // 然后才是其他组件
#include "queue.h"
#include "semphr.h"

/* USER CODE END Includes */

/* Exported types ------------------------------------------------------------*/
/* USER CODE BEGIN ET */

/* USER CODE END ET */

/* Exported constants --------------------------------------------------------*/
/* USER CODE BEGIN EC */
extern SPI_HandleTypeDef hspi1;
/* USER CODE END EC */

/* Exported macro ------------------------------------------------------------*/
/* USER CODE BEGIN EM */

/* USER CODE END EM */

/* Exported functions prototypes ---------------------------------------------*/
void Error_Handler(void);

/* USER CODE BEGIN EFP */

/* USER CODE END EFP */

/* Private defines -----------------------------------------------------------*/
/* 按键输入：全部内部上拉（IPU），按下读到 GPIO_PIN_RESET(低电平)。
 * KEY1 PC9 / KEY2 PA8 / KEY3 PC15 / KEY4 PC0 / KEYU PC13 / KEYD PC14 */
#define KEYU_Pin GPIO_PIN_13
#define KEYU_GPIO_Port GPIOC
#define KEYD_Pin GPIO_PIN_14
#define KEYD_GPIO_Port GPIOC
#define KEY3_Pin GPIO_PIN_15
#define KEY3_GPIO_Port GPIOC
#define KEY4_Pin GPIO_PIN_0
#define KEY4_GPIO_Port GPIOC
#define led1_Pin GPIO_PIN_1
#define led1_GPIO_Port GPIOC
#define ld3_Pin GPIO_PIN_3
#define ld3_GPIO_Port GPIOC
/* DMM 挡位检测输入：外部拨盘给出高电平表示当前挡位，故配置为下拉输入。
 * PB12=50V，PB13=10V，PB14=2V，PB15=10k，PC6=100k，PC7=1M；
 * 全低时默认 1k 挡（见 dmm.c 的 DMM_GetRange）。 */
#define DMM50V_Pin GPIO_PIN_12
#define DMM50V_GPIO_Port GPIOB
#define DMM10V_Pin GPIO_PIN_13
#define DMM10V_GPIO_Port GPIOB
#define DMM2V_Pin GPIO_PIN_14
#define DMM2V_GPIO_Port GPIOB
#define DMM10kOhm_Pin GPIO_PIN_15
#define DMM10kOhm_GPIO_Port GPIOB
#define DMM100kOhm_Pin GPIO_PIN_6
#define DMM100kOhm_GPIO_Port GPIOC
#define DMM1MOhm_Pin GPIO_PIN_7
#define DMM1MOhm_GPIO_Port GPIOC
#define BUZZER1_Pin GPIO_PIN_8
#define BUZZER1_GPIO_Port GPIOC
#define KEY1_Pin GPIO_PIN_9
#define KEY1_GPIO_Port GPIOC
#define KEY2_Pin GPIO_PIN_8
#define KEY2_GPIO_Port GPIOA
/* LCD 控制/背光：RS(命令/数据)、NSS(片选)、RST(复位)、BL(背光)。
 * 其中 NSS 与 BL 空闲电平相反：NSS 默认拉高（不选中），BL 默认拉低（熄灭）。 */
#define LCD_RS_Pin GPIO_PIN_12
#define LCD_RS_GPIO_Port GPIOC
#define LCD_NSS_Pin GPIO_PIN_2
#define LCD_NSS_GPIO_Port GPIOD
#define lcdRtS_Pin GPIO_PIN_4
#define lcdRtS_GPIO_Port GPIOB
#define LCD_BL_Pin GPIO_PIN_6
#define LCD_BL_GPIO_Port GPIOB

/* USER CODE BEGIN Private defines */

/* USER CODE END Private defines */

#ifdef __cplusplus
}
#endif

#endif /* __MAIN_H */
