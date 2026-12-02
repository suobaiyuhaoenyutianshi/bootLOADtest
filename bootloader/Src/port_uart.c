/**
 * @file    port_uart.c
 * @brief   UART 传输层：USART1 中断收字节 + 4 KB 环形缓冲 + AA55 帧解析。
 *
 * 数据流：
 *
 *   上位机
 *     │  USART1 RX 中断，每次 1 字节
 *     ▼
 *   4 KB 环形缓冲（s_ring）
 *     │  BootCore_Task() 里 Poll 取字节
 *     ▼
 *   逐字节状态机（SOF0 -> SOF1 -> CMD -> LEN -> PAYLOAD -> CRC）
 *     │  一帧收齐且 CRC16 正确
 *     ▼
 *   BootFrame 交给 BootCore
 *
 * 为什么用“逐字节中断 + 环形缓冲”，不用 DMA/空闲中断：
 *   - Bootloader 要尽量小，HAL 的 DMA+IDLE 会多占代码和 RAM；
 *   - 115200 下 1 字节约 87 us，72 MHz 的 M3 完全处理得过来；
 *   - 环形缓冲把“中断接收”和“主循环解析”解耦，主循环在擦 Flash
 *     时也不会丢数据。
 *
 * 为什么环形缓冲要 4 KB：
 *   上位机每 8 帧（8 × 256 B = 2 KB）才等一次 ACK。
 *   最后一帧可能触发 2 KB 页擦写，耗时 20~40 ms；
 *   这段时间数据继续进来，4 KB 留了足够余量。
 *
 * 注意：UART 版里日志和升级帧共用 USART1。
 *       日志全是 ASCII，不会出现 0xAA 0x55 帧头，解析器会自动跳过。
 */

#include "boot_port.h"

#include <string.h>
#include "stm32f1xx_hal.h"

/* huart1 定义在 boot_proto.c，两个版本共用同一个日志串口 */
extern UART_HandleTypeDef huart1;

/* 4 KB 环形缓冲：中断写 s_head，主循环读 s_tail */
#define UART_RX_RING_SIZE  4096u

static volatile uint8_t  s_ring[UART_RX_RING_SIZE];
static volatile uint16_t s_head;   /* 中断写位置 */
static volatile uint16_t s_tail;   /* 主循环读位置 */
static uint8_t s_rx_byte;          /* HAL_UART_Receive_IT 的单字节落点 */

/* 逐字节解析状态机 */
typedef enum
{
    UART_PARSE_SOF0 = 0,   /* 等 0xAA */
    UART_PARSE_SOF1,       /* 等 0x55 */
    UART_PARSE_CMD,        /* 命令字 */
    UART_PARSE_LEN0,       /* 长度低字节 */
    UART_PARSE_LEN1,       /* 长度高字节 */
    UART_PARSE_PAYLOAD,    /* 数据区 */
    UART_PARSE_CRC0,       /* CRC 低字节 */
    UART_PARSE_CRC1        /* CRC 高字节，校验并交付 */
} UartParseState;

static UartParseState s_parse_state;
static BootFrame s_frame;                       /* 正在拼的帧 */
static uint8_t s_body[3u + BOOT_MAX_PAYLOAD];   /* CMD+LEN+PAYLOAD，用于算 CRC */
static uint16_t s_body_pos;                     /* s_body 当前写位置 */
static uint16_t s_crc_lo;                       /* 暂存 CRC 低字节 */

/**
 * @brief 从环形缓冲取一个字节。
 *
 * @return 1=取到，0=空
 *
 * 单生产者（中断）/单消费者（主循环），不需要临界区：
 *   - 中断只改 s_head；
 *   - 主循环只改 s_tail；
 *   - uint16_t 在 M3 上单次读写是原子的。
 */
static int UartRingPop(uint8_t *byte)
{
    if (s_tail == s_head)
    {
        return 0;
    }
    *byte = s_ring[s_tail];
    s_tail = (uint16_t)((s_tail + 1u) % UART_RX_RING_SIZE);
    return 1;
}

/**
 * @brief 解析状态机复位，回到等 0xAA。
 *
 * 收到坏长度、坏 CRC 或未知状态时调用。
 * 注意：已经消费掉的字节不会回退，丢帧由上位机重传解决。
 */
static void UartParseReset(void)
{
    s_parse_state = UART_PARSE_SOF0;
    s_body_pos = 0u;
}

/**
 * @brief USART1 接收完成回调（每收到 1 字节进一次）。
 *
 * 只做两件事：
 *   1. 把字节放进环形缓冲（满则丢弃，让上位机重传）；
 *   2. 重新挂一次 HAL_UART_Receive_IT，形成连续接收。
 *
 * 不在中断里解析协议、不写 Flash，避免中断过长。
 */
void HAL_UART_RxCpltCallback(UART_HandleTypeDef *huart)
{
    if (huart->Instance == USART1)
    {
        uint16_t next = (uint16_t)((s_head + 1u) % UART_RX_RING_SIZE);

        if (next != s_tail)
        {
            s_ring[s_head] = s_rx_byte;
            s_head = next;
        }
        /* 环形缓冲满时：不覆盖旧数据，丢新字节；上位机等不到 ACK 会重传 */
        (void)HAL_UART_Receive_IT(&huart1, &s_rx_byte, 1u);
    }
}

/**
 * @brief USART1 错误回调：清溢出/噪声/帧错误/校验错误，然后重新挂接收。
 *
 * 不清标志的话，ORE 会让后续接收一直失败；
 * 清完重新 HAL_UART_Receive_IT 才能继续收。
 */
void HAL_UART_ErrorCallback(UART_HandleTypeDef *huart)
{
    if (huart->Instance == USART1)
    {
        __HAL_UART_CLEAR_OREFLAG(huart);
        __HAL_UART_CLEAR_NEFLAG(huart);
        __HAL_UART_CLEAR_FEFLAG(huart);
        __HAL_UART_CLEAR_PEFLAG(huart);
        (void)HAL_UART_Receive_IT(&huart1, &s_rx_byte, 1u);
    }
}

/**
 * @brief USART1 中断入口，交给 HAL 分发到 RxCplt/Error 回调。
 */
void USART1_IRQHandler(void)
{
    HAL_UART_IRQHandler(&huart1);
}

/**
 * @brief 初始化 UART 传输层：清环形缓冲、开 NVIC、挂第一字节接收。
 *
 * 串口本身的 115200/8N1 配置在 BootLog_Init() 里已经做过，
 * 这里只负责“接收中断 + 解析状态机”。
 */
static void BootPortUart_Init(void)
{
    s_head = 0u;   /* 环形缓冲写位置归零 */
    s_tail = 0u;   /* 环形缓冲读位置归零 */
    UartParseReset();   /* 解析状态机回到“等 0xAA” */

    /* USART1 中断优先级 1，抢占 0；比 SysTick 低一点即可 */
    HAL_NVIC_SetPriority(USART1_IRQn, 1u, 0u);
    HAL_NVIC_EnableIRQ(USART1_IRQn);   /* 打开 USART1 中断 */

    /* 清一次溢出标志，避免上电时残留的 ORE 让接收一直失败 */
    __HAL_UART_CLEAR_OREFLAG(&huart1);
    /* 挂第一个字节的接收中断；之后在回调里不断重新挂，形成连续接收 */
    (void)HAL_UART_Receive_IT(&huart1, &s_rx_byte, 1u);
}

/**
 * @brief 非阻塞取一帧。
 *
 * @param frame 输出帧
 * @return 1=取到一帧，0=暂时没有
 *
 * 解析顺序严格按帧格式：
 *   AA 55 | CMD | LEN_L LEN_H | PAYLOAD | CRC_L CRC_H
 *
 * s_body 的前 3 字节固定放 CMD/LEN_L/LEN_H，后面接 payload，
 * 这样 CRC16 可以直接对 s_body 连续算，不需要两段拼接。
 */
static int BootPortUart_Poll(BootFrame *frame)
{
    uint8_t byte;

    while (UartRingPop(&byte) != 0)
    {
        switch (s_parse_state)
        {
        case UART_PARSE_SOF0:
            if (byte == BOOT_SOF0)
            {
                s_parse_state = UART_PARSE_SOF1;
            }
            /* 不是 0xAA 就继续等，日志 ASCII 会在这里被跳过 */
            break;

        case UART_PARSE_SOF1:
            if (byte == BOOT_SOF1)
            {
                s_parse_state = UART_PARSE_CMD;
            }
            else if (byte != BOOT_SOF0)
            {
                /* 允许 AA AA 55 这种重叠帧头 */
                s_parse_state = UART_PARSE_SOF0;
            }
            break;

        case UART_PARSE_CMD:
            s_frame.cmd = byte;
            s_body[0] = byte;
            s_body_pos = 1u;
            s_parse_state = UART_PARSE_LEN0;
            break;

        case UART_PARSE_LEN0:
            s_frame.len = byte;
            s_body[1] = byte;
            s_body_pos = 2u;
            s_parse_state = UART_PARSE_LEN1;
            break;

        case UART_PARSE_LEN1:
            s_frame.len |= (uint16_t)((uint16_t)byte << 8);
            s_body[2] = byte;
            s_body_pos = 3u;
            if (s_frame.len > BOOT_MAX_PAYLOAD)
            {
                /* 长度非法，立即丢弃，防止 s_frame.payload 越界 */
                UartParseReset();
            }
            else if (s_frame.len == 0u)
            {
                s_parse_state = UART_PARSE_CRC0;
            }
            else
            {
                s_parse_state = UART_PARSE_PAYLOAD;
            }
            break;

        case UART_PARSE_PAYLOAD:
            /* s_body_pos 从 3 开始，payload 下标 = s_body_pos - 3 */
            s_frame.payload[s_body_pos - 3u] = byte;
            s_body[s_body_pos] = byte;
            s_body_pos++;
            if ((uint16_t)(s_body_pos - 3u) >= s_frame.len)
            {
                s_parse_state = UART_PARSE_CRC0;
            }
            break;

        case UART_PARSE_CRC0:
            s_crc_lo = byte;
            s_parse_state = UART_PARSE_CRC1;
            break;

        case UART_PARSE_CRC1:
        {
            uint16_t crc_rx = (uint16_t)((uint16_t)s_crc_lo | ((uint16_t)byte << 8));
            uint16_t crc_calc = BootCrc16(s_body, (uint32_t)s_frame.len + 3u);

            UartParseReset();
            if (crc_rx == crc_calc)
            {
                *frame = s_frame;
                return 1;
            }
            /* CRC 不对：丢帧，重新找 0xAA；上位机会重传 */
            break;
        }

        default:
            UartParseReset();
            break;
        }
    }

    return 0;
}

/**
 * @brief 发送一帧。
 *
 * 先把 BootFrame 编码成字节流，再阻塞发送。
 * 1000 ms 超时足够 267 字节在 115200 下发完；
 * 如果发不出去（硬件异常），直接返回，让上层超时重试。
 */
static void BootPortUart_Send(const BootFrame *frame)
{
    /* 最大帧：payload 260 + 帧头/长度/CRC 7 字节 */
    uint8_t out[BOOT_MAX_PAYLOAD + 7u];
    /* 编码成 AA 55 | CMD | LEN | PAYLOAD | CRC16；失败返回 0 */
    uint16_t len = BootFrame_Encode(frame, out, (uint16_t)sizeof(out));

    if (len > 0u)
    {
        /* 阻塞发送，1000 ms 超时足够 267 字节在 115200 下发完。
         * 发失败也不重试，让上位机超时后 PING/重传。 */
        (void)HAL_UART_Transmit(&huart1, out, len, 1000u);
    }
}

/* 两个版本只在这里“选端口”：boot_uart 链接本文件，boot_can 链接 port_can.c */
const BootPort g_bootPort =
{
    .Init = BootPortUart_Init,   /* 开中断、挂第一字节接收 */
    .Poll = BootPortUart_Poll,   /* 主循环非阻塞取一帧 */
    .Send = BootPortUart_Send    /* 编码成 AA55 帧后阻塞发送 */
};
