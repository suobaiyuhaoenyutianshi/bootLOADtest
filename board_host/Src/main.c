/**
 * @file    main.c
 * @brief   C8T6 板卡上位机入口（方案 B2：PC → C8T6 → RCT6）。
 *
 * 角色：
 *   C8T6 不是被升级的目标，它是“会重试的 UART 中继/上位机”：
 *     USART2(PA2/PA3)  <- PC 发来的 START/DATA/END
 *     USART1(PA9/PA10) -> RCT6 Bootloader
 *
 * 为什么不在 C8T6 上存整包：
 *   C8T6 只有 64 KB Flash / 20 KB RAM，238 KB 的 app.bin 放不下。
 *   本工程只缓存一个 8 帧窗口（2 KB），收到一个窗口就转发、
 *   等目标 ACK 后再 ACK 给 PC，形成背压。
 *
 * 时钟：HSE 8 MHz -> PLL x9 -> 72 MHz
 *   APB1 = 36 MHz（USART2 挂 APB1）
 *   APB2 = 72 MHz（USART1 挂 APB2）
 *   两个串口都配置为 115200 8N1，HAL 会自动算 BRR。
 */

#include "host.h"
#include "host_port.h"

#include "stm32f1xx_hal.h"

static void SystemClock_Config(void);

void SysTick_Handler(void)
{
    HAL_IncTick();
}

void HardFault_Handler(void)
{
    for (;;)
    {
    }
}

/**
 * @brief 致命错误：关中断停住，方便调试器 attach。
 *
 * port_uart.c 在 HAL_UART_Init 失败时也会调用这里。
 */
void Error_Handler(void)
{
    __disable_irq();
    for (;;)
    {
    }
}

int main(void)
{
    HAL_Init();
    SystemClock_Config();

    /* 先初始化两个 UART，再初始化状态机；
     * 状态机初始化只清变量，不会漏掉已经到达的字节。 */
    HostPort_Init();
    HostCore_Init();

    for (;;)
    {
        /* 非阻塞主循环：
         *   收 PC 帧 -> 组窗口 -> 转发给 RCT6 -> 处理 ACK/超时
         * 任何一步都不死等，HAL_Delay(1) 只让出 1 ms。 */
        HostCore_Task();
        HAL_Delay(1u);
    }
}

/**
 * @brief 72 MHz 系统时钟。
 *
 * 与 bootloader 的时钟配置保持一致，保证 UART 波特率计算一致。
 */
static void SystemClock_Config(void)
{
    RCC_OscInitTypeDef osc = {0};
    RCC_ClkInitTypeDef clk = {0};

    osc.OscillatorType = RCC_OSCILLATORTYPE_HSE;
    osc.HSEState = RCC_HSE_ON;
    osc.HSEPredivValue = RCC_HSE_PREDIV_DIV1;
    osc.HSIState = RCC_HSI_ON;
    osc.PLL.PLLState = RCC_PLL_ON;
    osc.PLL.PLLSource = RCC_PLLSOURCE_HSE;
    osc.PLL.PLLMUL = RCC_PLL_MUL9;
    if (HAL_RCC_OscConfig(&osc) != HAL_OK)
    {
        Error_Handler();
    }

    clk.ClockType = RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_SYSCLK |
                    RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
    clk.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
    clk.AHBCLKDivider = RCC_SYSCLK_DIV1;
    clk.APB1CLKDivider = RCC_HCLK_DIV2; /* 36 MHz */
    clk.APB2CLKDivider = RCC_HCLK_DIV1; /* 72 MHz */
    if (HAL_RCC_ClockConfig(&clk, FLASH_LATENCY_2) != HAL_OK)
    {
        Error_Handler();
    }
}
