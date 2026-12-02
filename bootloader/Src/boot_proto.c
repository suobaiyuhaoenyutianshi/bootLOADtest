/**
 * @file    boot_proto.c
 * @brief   升级协议的“公共工具”：CRC、帧编码、串口日志。
 *
 * 这一层和 UART/CAN 硬件无关，两个版本共用。
 *
 * 为什么需要两层 CRC：
 *   1. 帧内 CRC16：只保护 UART 的一帧（CMD+LEN+PAYLOAD）。
 *      串口线受干扰时，尽快在单帧层面发现并丢弃，
 *      避免把坏数据写进 Flash。
 *      CAN 版不用它：单帧由硬件 CRC15 + ACK 槽保护。
 *   2. 整包 CRC32：保护整个 App 镜像。
 *      即使每一帧 CRC16 都通过，也不能保证 Flash 写入、页拼接、
 *      上位机读文件没有问题；END 时用 CRC32 做最终验收。
 *
 * CRC 参数固定，上位机 `iap_host.py` 必须完全一致：
 *   CRC16: CCITT-FALSE, poly=0x1021, init=0xFFFF, 不取反
 *   CRC32: poly=0xEDB88320, init=0xFFFFFFFF, 结果取反（标准 CRC32）
 *
 * 逻辑主线：
 *   port_uart.c 用 BootFrame_Encode() 打包 ACK、用 BootCrc16() 校验来帧；
 *   boot_core.c 用 BootCrc32Start/Update/Finish() 累积整包校验；
 *   所有模块通过 BootLog_* 输出 ASCII 日志。
 */

#include "boot.h"

#include <string.h>
#include "stm32f1xx_hal.h"

/* Bootloader 与上位机共用的 UART1 句柄：
 *   UART 版 -> 升级数据 + 日志
 *   CAN  版 -> 只做日志
 * 放在这里是为了让两个版本都能用同一套 BootLog_* 函数。 */
UART_HandleTypeDef huart1;

/* ============================== CRC ============================== */

/**
 * @brief 计算 CRC16-CCITT-FALSE。
 *
 * @param data 数据首地址
 * @param len  字节数
 *
 * @retval 16 位 CRC 值
 * @note 纯 RAM 计算，无阻塞，可在中断上下文调用。
 *
 * 为什么不用查表：
 *   一帧最大 260 字节，72 MHz 下逐位算完全跟得上；
 *   查表会多占 512 字节 Flash，而 Bootloader 只有 16 KB，能省则省。
 */
uint16_t BootCrc16(const uint8_t *data, uint32_t len)
{
    uint16_t crc = 0xFFFFu;

    for (uint32_t i = 0; i < len; i++)
    {
        /* 把当前字节放到高 8 位，再逐位异或多项式 */
        crc ^= (uint16_t)((uint16_t)data[i] << 8);
        for (uint8_t bit = 0; bit < 8u; bit++)
        {
            if ((crc & 0x8000u) != 0u)
            {
                crc = (uint16_t)((uint16_t)(crc << 1) ^ 0x1021u);
            }
            else
            {
                crc = (uint16_t)(crc << 1);
            }
        }
    }
    return crc;
}

/**
 * @brief CRC32 初值。
 *
 * 标准 CRC32 的中间值从 0xFFFFFFFF 开始，
 * 这样分多次 Update 和一次性计算的结果一致。
 *
 * @param 无
 * @retval 0xFFFFFFFF
 * @note 纯常量返回，任意上下文可调用。
 */
uint32_t BootCrc32Start(void)
{
    return 0xFFFFFFFFu;
}

/**
 * @brief 增量更新 CRC32。
 *
 * 每收到一帧 DATA 就调用一次，不需要把整个 App 缓存在 RAM 里。
 * F103RCT6 只有 48 KB RAM，238 KB 的 App 不可能整包缓存。
 *
 * @param crc  上一次的中间值（第一次传 BootCrc32Start()）
 * @param data 新数据
 * @param len  字节数
 *
 * @retval 更新后的 CRC32 中间值（未取反）
 * @note 纯 RAM 计算，无阻塞；可在主循环/中断上下文调用。
 */
uint32_t BootCrc32Update(uint32_t crc, const uint8_t *data, uint32_t len)
{
    for (uint32_t i = 0; i < len; i++)
    {
        crc ^= data[i];
        for (uint8_t bit = 0; bit < 8u; bit++)
        {
            if ((crc & 1u) != 0u)
            {
                crc = (crc >> 1) ^ 0xEDB88320u;
            }
            else
            {
                crc >>= 1;
            }
        }
    }
    return crc;
}

/**
 * @brief CRC32 收尾：按标准做一次按位取反。
 *
 * @param crc 增量计算得到的中间值
 * @retval 取反后的最终 CRC32
 * @note 纯计算，无阻塞，任意上下文可调用；整包只应调用一次。
 */
uint32_t BootCrc32Finish(uint32_t crc)
{
    return crc ^ 0xFFFFFFFFu;
}

/* ============================ 帧编码 ============================ */

/**
 * @brief 把 BootFrame 编码成 UART 线上的字节流。
 *
 * 输出布局（偏移从 0 开始）：
 *
 *   0      1      2     3      4      5 ... 5+len-1  5+len  6+len
 *   +------+------+-----+------+------+-------------+-------+-------+
 *   | 0xAA | 0x55 | CMD | LEN_L| LEN_H|  PAYLOAD    |CRC_L  |CRC_H  |
 *   +------+------+-----+------+------+-------------+-------+-------+
 *
 * @param frame    待编码的帧
 * @param out      输出缓冲区
 * @param out_size 输出缓冲区大小
 *
 * @retval 实际写入 out 的字节数；0=参数错误或缓冲区不足
 * @note 纯内存操作，无阻塞，任意上下文可调用。
 *
 * 注意：CRC 覆盖范围是 CMD + LEN + PAYLOAD，
 * 不包含 SOF（0xAA55），这样接收端可以在任意位置重新同步。
 */
uint16_t BootFrame_Encode(const BootFrame *frame, uint8_t *out, uint16_t out_size)
{
    uint16_t total;

    if ((frame == NULL) || (out == NULL) || (frame->len > BOOT_MAX_PAYLOAD))
    {
        return 0;
    }

    total = (uint16_t)(frame->len + 7u); /* 2 SOF + 1 CMD + 2 LEN + payload + 2 CRC */
    if (out_size < total)
    {
        return 0;
    }

    out[0] = BOOT_SOF0;
    out[1] = BOOT_SOF1;
    out[2] = frame->cmd;
    out[3] = (uint8_t)(frame->len & 0xFFu);         /* 小端：先低字节 */
    out[4] = (uint8_t)((frame->len >> 8) & 0xFFu);  /* 再高字节 */
    if (frame->len > 0u)
    {
        memcpy(&out[5], frame->payload, frame->len);
    }

    {
        /* CRC 从 CMD 开始算，长度 = CMD(1) + LEN(2) + PAYLOAD(len) */
        uint16_t crc = BootCrc16(&out[2], (uint32_t)frame->len + 3u);
        out[5u + frame->len] = (uint8_t)(crc & 0xFFu);
        out[6u + frame->len] = (uint8_t)((crc >> 8) & 0xFFu);
    }

    return total;
}

/* ============================== 日志 ============================== */

/**
 * @brief 初始化日志串口 USART1：PA9=TX，PA10=RX，115200 8N1。
 *
 * 为什么不用 printf：
 *   printf 会拖入 newlib 的格式化和浮点支持，Flash 占用明显变大；
 *   Bootloader 只需要打印“长度/CRC/状态”，用几个小函数就够了。
 *
 * 注意：UART 版里这个串口同时接收升级帧，日志和协议共用一条线。
 *       日志全部是 ASCII（<0x80），不会出现 0xAA 0x55 帧头，
 *       上位机解析器会自动跳过。
 *
 * @param 无
 * @retval 无
 * @note 只能在 main 初始化阶段调用；HAL_UART_Init 内部会阻塞等待外设就绪。
 */
void BootLog_Init(void)
{
    GPIO_InitTypeDef gpio = {0};

    __HAL_RCC_USART1_CLK_ENABLE();
    __HAL_RCC_GPIOA_CLK_ENABLE();

    /* PA9 = USART1_TX，复用推挽 */
    gpio.Pin = GPIO_PIN_9;
    gpio.Mode = GPIO_MODE_AF_PP;
    gpio.Speed = GPIO_SPEED_FREQ_HIGH;
    HAL_GPIO_Init(GPIOA, &gpio);

    /* PA10 = USART1_RX，浮空输入 */
    gpio.Pin = GPIO_PIN_10;
    gpio.Mode = GPIO_MODE_INPUT;
    gpio.Pull = GPIO_NOPULL;
    HAL_GPIO_Init(GPIOA, &gpio);

    huart1.Instance = USART1;
    huart1.Init.BaudRate = BOOT_UART_BAUD;
    huart1.Init.WordLength = UART_WORDLENGTH_8B;
    huart1.Init.StopBits = UART_STOPBITS_1;
    huart1.Init.Parity = UART_PARITY_NONE;
    huart1.Init.Mode = UART_MODE_TX_RX;
    huart1.Init.HwFlowCtl = UART_HWCONTROL_NONE;
    huart1.Init.OverSampling = UART_OVERSAMPLING_16;
    (void)HAL_UART_Init(&huart1);
}

/**
 * @brief 阻塞发送一段原始字节。
 *
 * 只在主循环/初始化阶段调用，不在中断里调用；
 * 200 ms 超时足够发完一条日志，发不出去也不死等。
 *
 * @param data 待发送的字节
 * @param len  字节数
 * @retval 无（发送失败也不上报）
 * @note 阻塞发送，最长 200 ms；只能在主循环/初始化阶段调用，不能进中断。
 */
static void BootLog_Tx(const uint8_t *data, uint16_t len)
{
    (void)HAL_UART_Transmit(&huart1, (uint8_t *)data, len, 200u);
}

/**
 * @brief 输出字符串。
 *
 * @param s 以 '\0' 结尾的字符串；NULL 时忽略
 * @retval 无
 * @note 阻塞发送，只能在主循环/初始化阶段调用，不能进中断。
 */
void BootLog_Str(const char *s)
{
    if (s != NULL)
    {
        BootLog_Tx((const uint8_t *)s, (uint16_t)strlen(s));
    }
}

/**
 * @brief 输出 8 位十六进制（固定 8 个字符，不足补 0）。
 *
 * 用于打印地址、CRC、长度，方便和 map/上位机对数。
 *
 * @param value 待打印的 32 位值
 * @retval 无
 * @note 固定阻塞发送 8 字节，只能在主循环/初始化阶段调用。
 */
void BootLog_Hex(uint32_t value)
{
    static const char hex[] = "0123456789ABCDEF";
    char buf[8];

    for (uint8_t i = 0; i < 8u; i++)
    {
        buf[7u - i] = hex[value & 0xFu];
        value >>= 4;
    }
    BootLog_Tx((const uint8_t *)buf, 8u);
}

/**
 * @brief 输出十进制（无前导零）。
 *
 * 先倒序生成，再倒序发送；避免为了一个数字拖入 printf。
 *
 * @param value 待打印的 32 位值
 * @retval 无
 * @note 逐字符阻塞发送，只能在主循环/初始化阶段调用。
 */
void BootLog_Dec(uint32_t value)
{
    char buf[10];
    uint8_t i = 0;

    if (value == 0u)
    {
        BootLog_Tx((const uint8_t *)"0", 1u);
        return;
    }

    while ((value > 0u) && (i < sizeof(buf)))
    {
        buf[i++] = (char)('0' + (value % 10u));
        value /= 10u;
    }
    while (i > 0u)
    {
        i--;
        BootLog_Tx((const uint8_t *)&buf[i], 1u);
    }
}

/**
 * @brief 输出 CRLF。
 *
 * @param 无
 * @retval 无
 * @note 阻塞发送 2 字节，只能在主循环/初始化阶段调用。
 */
void BootLog_Line(void)
{
    BootLog_Tx((const uint8_t *)"\r\n", 2u);
}
