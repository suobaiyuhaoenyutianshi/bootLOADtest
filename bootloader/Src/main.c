/**
 * @file    main.c
 * @brief   Bootloader 入口：时钟、日志串口、传输层、升级主循环。
 *
 * 这个工程和 App 是两个独立程序：
 *   - Bootloader 链接在 0x08000000，只占 16 KB；
 *   - App 链接在 0x08004000，升级时由本程序擦写。
 *
 * 为什么不用 FreeRTOS：
 *   升级过程只有“收帧 -> 写 Flash -> 校验 -> 跳转”一条主线，
 *   没有并发业务；不引入调度器可以让代码更小、时序更确定，
 *   也避免在擦 Flash 时被任务切换打断。
 *
 * 时钟：
 *   HSE 8 MHz -> PLL x9 -> SYSCLK 72 MHz
 *   AHB  = 72 MHz
 *   APB1 = 36 MHz  <- CAN 位定时按这个算
 *   APB2 = 72 MHz
 */

#include "boot.h"
#include "boot_core.h"
#include "boot_port.h"

#include "stm32f1xx_hal.h"

static void SystemClock_Config(void);

/**
 * @brief SysTick 中断：只给 HAL 提供 1 ms 时基。
 *
 * Bootloader 里所有超时（等待 START、接收断流、Flash 操作重试）
 * 都依赖 HAL_GetTick()，所以 SysTick 必须保持运行。
 *
 * @param 无
 * @retval 无
 * @note 中断上下文：只自增 HAL 的毫秒计数，必须保持极短，
 *       不得在此调用任何阻塞函数（HAL_Delay/Flash 擦写/串口发送）。
 */
void SysTick_Handler(void)
{
    HAL_IncTick();
}

/**
 * @brief HardFault 兜底。
 *
 * Bootloader 很小，如果这里进来，通常是：
 *   - 向量表/栈被写坏；
 *   - 跳转前没有正确设置 MSP；
 *   - Flash 里取到了非法指令。
 * 停在死循环，方便调试器 attach 看 PC/LR。
 *
 * @param 无
 * @retval 无（永不返回）
 * @note 异常上下文：这里只做死循环，不再访问外设或打印日志，
 *       避免二次异常把现场覆盖掉。
 */
void HardFault_Handler(void)
{
    for (;;)
    {
    }
}

/**
 * @brief 致命错误兜底：关中断后停住，避免带病继续跑。
 *
 * @param 无
 * @retval 无（永不返回）
 * @note 时钟/PLL 配置失败时调用；关中断后死循环，等待调试器。
 */
void Error_Handler(void)
{
    __disable_irq();
    for (;;)
    {
    }
}

/**
 * @brief Bootloader 主函数。
 *
 * 初始化顺序很重要：
 *   1. HAL_Init()        -> SysTick、NVIC 分组、Flash 预取等
 *   2. SystemClock_Config()-> 72 MHz，CAN 才能得到准确的 36 MHz APB1
 *   3. BootLog_Init()    -> USART1 日志（UART 版同时也是升级口）
 *   4. g_bootPort.Init() -> 打开 UART RX 中断 / CAN 外设
 *   5. BootCore_Init()   -> 读 Meta、BKP，决定等升级还是 3 秒后跳 App
 *
 * 主循环只做两件事：
 *   - BootCore_Task() 轮询传输层、处理协议、写 Flash；
 *   - HAL_Delay(1) 让出 1 ms，避免空转占满 CPU（中断仍然照常响应）。
 *
 * @param 无
 * @retval int 标准 main 返回值；正常不会返回（主循环永不退出）
 * @note 主循环上下文；只有 BootCore_Task()/HAL_Delay() 会阻塞，
 *       跳转 App 成功后本函数不再返回。
 */
int main(void)
{
    HAL_Init();              /* 1. HAL 初始化：SysTick、NVIC 分组、Flash 预取 */
    SystemClock_Config();    /* 2. 配到 72 MHz；CAN 位定时依赖 APB1=36 MHz */

    /* 两个版本都用 USART1 打日志：
     *   UART 版：日志和升级帧共用 PA9/PA10；
     *   CAN  版：PA9/PA10 只做日志，CAN 走 PA11/PA12。 */
    BootLog_Init();   /* 3. USART1 PA9/PA10，115200 8N1 */
    BootLog_Str("\r\nSTM32F103 bootloader\r\n");
#if defined(BOOT_TRANSPORT_CAN)
    BootLog_Str("transport: CAN1 PA11/PA12 ");
    BootLog_Dec(BOOT_CAN_BITRATE_KBPS);
    BootLog_Str(" kbps\r\n");
#else
    BootLog_Str("transport: USART1 PA9/PA10 ");
    BootLog_Dec(BOOT_UART_BAUD);
    BootLog_Str(" bps\r\n");
#endif

    /* 4. 传输层只负责“收一帧/发一帧”，不关心升级流程：
     *    UART 版打开 RX 中断，CAN 版配置并启动 CAN1。 */
    g_bootPort.Init();

    /* 5. 读 Meta / BKP，决定本次上电是等升级还是 3 秒后跳 App */
    BootCore_Init();

    for (;;)
    {
        /* 取帧、分发命令、处理超时和 LED；内部保证非阻塞 */
        BootCore_Task();
        /* 让出 1 ms，避免主循环空转占满 CPU；中断仍然照常响应 */
        HAL_Delay(1u);
    }
}

/**
 * @brief 配置 72 MHz 系统时钟。
 *
 * 为什么固定 72 MHz：
 *   - F103 的最高主频，Flash 等待周期固定 FLASH_LATENCY_2；
 *   - APB1 = 36 MHz，CAN 的 500 kbps / 1 Mbps 位定时都按这个频率计算；
 *   - UART 115200 的误差也在可接受范围内。
 *
 * @param 无
 * @retval 无
 * @note 只能在 main() 初始化阶段调用；HAL_RCC_OscConfig/ClockConfig
 *       内部会等待 HSE/PLL 稳定，属于阻塞操作，不能在中断里调用。
 */
static void SystemClock_Config(void)
{
    RCC_OscInitTypeDef osc = {0};
    RCC_ClkInitTypeDef clk = {0};

    /* HSE 8 MHz 直接进 PLL，9 倍频到 72 MHz */
    osc.OscillatorType = RCC_OSCILLATORTYPE_HSE;   /* 使用外部高速晶振 */
    osc.HSEState = RCC_HSE_ON;                     /* 打开 HSE */
    osc.HSEPredivValue = RCC_HSE_PREDIV_DIV1;      /* HSE 不分频，8 MHz 进 PLL */
    osc.HSIState = RCC_HSI_ON;                     /* 保留 HSI，HSE 失败时可用 */
    osc.PLL.PLLState = RCC_PLL_ON;                 /* 打开 PLL */
    osc.PLL.PLLSource = RCC_PLLSOURCE_HSE;         /* PLL 输入选 HSE */
    osc.PLL.PLLMUL = RCC_PLL_MUL9;                 /* 8 MHz × 9 = 72 MHz */
    if (HAL_RCC_OscConfig(&osc) != HAL_OK)
    {
        Error_Handler();   /* 晶振/PLL 起不来，停在这里等调试器 */
    }

    clk.ClockType = RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_SYSCLK |
                    RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;  /* 四个时钟都要配 */
    clk.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;   /* 系统时钟选 PLL */
    clk.AHBCLKDivider = RCC_SYSCLK_DIV1;          /* AHB = 72 MHz */
    clk.APB1CLKDivider = RCC_HCLK_DIV2;           /* APB1 = 36 MHz，CAN 位定时按这个算 */
    clk.APB2CLKDivider = RCC_HCLK_DIV1;           /* APB2 = 72 MHz */
    /* 72 MHz 下 Flash 需要 2 个等待周期，否则取指会出错 */
    if (HAL_RCC_ClockConfig(&clk, FLASH_LATENCY_2) != HAL_OK)
    {
        Error_Handler();   /* 时钟切换失败，停在这里 */
    }
}
