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
 *
 * 调用关系（自本文件向下）：
 *   main()
 *     ├─ HAL_Init()            复位外设、配置 SysTick 1 ms
 *     ├─ SystemClock_Config()  8 MHz HSE → PLL ×9 → 72 MHz
 *     ├─ HostPort_Init()       port_uart.c：双 UART + NVIC + 首个接收中断
 *     ├─ HostCore_Init()       host_core.c：清会话变量，进入 IDLE
 *     └─ while(1) HostCore_Task() + HAL_Delay(1)
 *
 * 关键流程：主循环每 1 ms 轮询上游 PC 帧和下游 RCT6 ACK，
 * 组成 8 帧窗口后转发，并在超时后重发/PING；整个过程不阻塞等待。
 *
 * 中断上下文：
 *   SysTick_Handler 只调用 HAL_IncTick()；
 *   USART1/2_IRQHandler 在 port_uart.c，只把 1 字节压入环形缓冲。
 */

#include "host.h"
#include "host_port.h"

#include "stm32f1xx_hal.h"

static void SystemClock_Config(void);

/**
 * @brief SysTick 1 ms 中断：只累加 HAL 毫秒计数。
 *
 * @note 中断上下文；HAL_Delay/HostPort_GetTick 都依赖这里递增的 tick。
 */
void SysTick_Handler(void)
{
    HAL_IncTick();
}

/**
 * @brief 硬件异常兜底：死循环，保留现场供调试器 attach 查看。
 *
 * @note 中断/异常上下文；不会返回，也不清异常标志。
 */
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
 *
 * @note 可在任意上下文调用；关全局中断后死循环，不返回。
 */
void Error_Handler(void)
{
    __disable_irq();
    for (;;)
    {
    }
}

/**
 * @brief 程序入口：初始化时钟与 UART，然后进入非阻塞升级转发主循环。
 *
 * @retval 不会返回（嵌入式 main 的无限循环）
 * @note 主循环每次 HostCore_Task() 后 HAL_Delay(1)，把 CPU 让给中断，
 *       避免 UART 接收溢出；HostCore_Task 本身不阻塞。
 */
int main(void)
{
    HAL_Init();
    SystemClock_Config();

    /* 先初始化两个 UART，再初始化状态机；
     * 状态机初始化只清变量，不会漏掉已经到达的字节。 */
    /* 顺序说明：UART 先开中断接收，早到的字节进入环形缓冲；
     * HostCore_Init 只清会话变量，不会清空已经入环的数据。 */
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
 *
 * 配置步骤：
 *   1) HSE 8 MHz 起振，PLL 源选 HSE、×9 得 72 MHz；
 *   2) SYSCLK 选 PLL，AHB 不分频；
 *   3) APB1 二分频 = 36 MHz（USART2 上限 36 MHz）；
 *   4) APB2 不分频 = 72 MHz（USART1 挂 APB2）；
 *   5) Flash 等待周期 2（72 MHz 下必须 ≥2）。
 *
 * @note 阻塞式配置，仅启动时调用一次；失败进入 Error_Handler()。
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
