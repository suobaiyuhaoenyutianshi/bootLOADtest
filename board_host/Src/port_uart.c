/**
 * @file    port_uart.c
 * @brief   C8T6 板卡上位机的双 UART 传输层。
 *
 *   USART1 PA9/PA10  -> 目标板 RCT6（下游，发升级帧）
 *   USART2 PA2/PA3   -> PC / 镜像源（上游，收 START/DATA/END）
 *
 * 设计原则和 Bootloader 一样：
 *   中断只把 1 个字节放进环形缓冲，解析/CRC 全部在主循环做。
 *   这样即使主循环正在转发上一窗口，也不会因为中断太长而丢字节。
 */

#include "host_port.h"
#include "host_proto.h"

#include <string.h>
#include "stm32f1xx_hal.h"

/* main.c 里的致命错误兜底 */
void Error_Handler(void);

/* 两个方向各 4 KB 环形缓冲：
 *   一个 8 帧窗口最多 8 × 265 = 2120 B，2 KB 会刚好不够；
 *   4 KB 能完整吸收一个窗口，C8T6 的 20 KB RAM 也放得下。 */
#define HOST_RX_RING_SIZE  4096u

UART_HandleTypeDef huart1;   /* 下游：RCT6 */
UART_HandleTypeDef huart2;   /* 上游：PC */

typedef struct
{
    uint8_t           buf[HOST_RX_RING_SIZE];
    volatile uint16_t head;
    volatile uint16_t tail;
} HostRing;

typedef struct
{
    UART_HandleTypeDef *huart;
    HostRing            ring;
    HostParser          parser;
    uint8_t             rx_byte;
} HostLink;

static HostLink s_up;    /* USART2 */
static HostLink s_down;  /* USART1 */

/* ============================ 环形缓冲 ============================ */

static void HostRing_Reset(HostRing *ring)
{
    ring->head = 0u;
    ring->tail = 0u;
}

/* 中断里调用：只写一个字节 */
static void HostRing_Push(HostRing *ring, uint8_t byte)
{
    uint16_t next = (uint16_t)((ring->head + 1u) % HOST_RX_RING_SIZE);

    if (next != ring->tail)
    {
        ring->buf[ring->head] = byte;
        ring->head = next;
    }
    /* 满了就丢新字节；发送方等不到 ACK 会重传 */
}

/* 主循环调用：没有数据返回 0 */
static int HostRing_Pop(HostRing *ring, uint8_t *byte)
{
    if (ring->head == ring->tail)
    {
        return 0;
    }
    *byte = ring->buf[ring->tail];
    ring->tail = (uint16_t)((ring->tail + 1u) % HOST_RX_RING_SIZE);
    return 1;
}

/* ============================ 中断回调 ============================ */

/**
 * @brief 每收到 1 个字节进一次。
 *
 * 只做两件事：入环形缓冲、重新挂接收。
 * 不解析、不算 CRC、不转发——这些留给主循环。
 */
void HAL_UART_RxCpltCallback(UART_HandleTypeDef *huart)
{
    if (huart->Instance == USART1)
    {
        HostRing_Push(&s_down.ring, s_down.rx_byte);
        (void)HAL_UART_Receive_IT(&huart1, &s_down.rx_byte, 1u);
    }
    else if (huart->Instance == USART2)
    {
        HostRing_Push(&s_up.ring, s_up.rx_byte);
        (void)HAL_UART_Receive_IT(&huart2, &s_up.rx_byte, 1u);
    }
}

/**
 * @brief 串口错误回调：清 ORE/NE/FE/PE，然后重新挂接收。
 *
 * 不清 ORE 的话，后续接收会一直失败；这也是“波特率不对/线太长”
 * 时最常见的现象之一。
 */
void HAL_UART_ErrorCallback(UART_HandleTypeDef *huart)
{
    if (huart->Instance == USART1)
    {
        __HAL_UART_CLEAR_OREFLAG(huart);
        __HAL_UART_CLEAR_NEFLAG(huart);
        __HAL_UART_CLEAR_FEFLAG(huart);
        __HAL_UART_CLEAR_PEFLAG(huart);
        (void)HAL_UART_Receive_IT(&huart1, &s_down.rx_byte, 1u);
    }
    else if (huart->Instance == USART2)
    {
        __HAL_UART_CLEAR_OREFLAG(huart);
        __HAL_UART_CLEAR_NEFLAG(huart);
        __HAL_UART_CLEAR_FEFLAG(huart);
        __HAL_UART_CLEAR_PEFLAG(huart);
        (void)HAL_UART_Receive_IT(&huart2, &s_up.rx_byte, 1u);
    }
}

void USART1_IRQHandler(void)
{
    HAL_UART_IRQHandler(&huart1);
}

void USART2_IRQHandler(void)
{
    HAL_UART_IRQHandler(&huart2);
}

/* ============================ 初始化 ============================ */

static void HostUart_GpioInit(void)
{
    GPIO_InitTypeDef gpio = {0};

    __HAL_RCC_GPIOA_CLK_ENABLE();

    /* USART1：PA9=TX，PA10=RX */
    gpio.Pin = GPIO_PIN_9;
    gpio.Mode = GPIO_MODE_AF_PP;
    gpio.Speed = GPIO_SPEED_FREQ_HIGH;
    HAL_GPIO_Init(GPIOA, &gpio);

    gpio.Pin = GPIO_PIN_10;
    gpio.Mode = GPIO_MODE_INPUT;
    gpio.Pull = GPIO_NOPULL;
    HAL_GPIO_Init(GPIOA, &gpio);

    /* USART2：PA2=TX，PA3=RX */
    gpio.Pin = GPIO_PIN_2;
    gpio.Mode = GPIO_MODE_AF_PP;
    gpio.Speed = GPIO_SPEED_FREQ_HIGH;
    HAL_GPIO_Init(GPIOA, &gpio);

    gpio.Pin = GPIO_PIN_3;
    gpio.Mode = GPIO_MODE_INPUT;
    gpio.Pull = GPIO_NOPULL;
    HAL_GPIO_Init(GPIOA, &gpio);
}

static void HostUart_Config(UART_HandleTypeDef *huart, USART_TypeDef *instance)
{
    huart->Instance = instance;
    huart->Init.BaudRate = 115200u;
    huart->Init.WordLength = UART_WORDLENGTH_8B;
    huart->Init.StopBits = UART_STOPBITS_1;
    huart->Init.Parity = UART_PARITY_NONE;
    huart->Init.Mode = UART_MODE_TX_RX;
    huart->Init.HwFlowCtl = UART_HWCONTROL_NONE;
    huart->Init.OverSampling = UART_OVERSAMPLING_16;

    if (HAL_UART_Init(huart) != HAL_OK)
    {
        Error_Handler();
    }
}

uint32_t HostPort_GetTick(void)
{
    return HAL_GetTick();
}

void HostPort_Init(void)
{
    HostRing_Reset(&s_up.ring);
    HostRing_Reset(&s_down.ring);
    HostParser_Init(&s_up.parser);
    HostParser_Init(&s_down.parser);

    HostUart_GpioInit();

    __HAL_RCC_USART1_CLK_ENABLE();
    __HAL_RCC_USART2_CLK_ENABLE();

    HostUart_Config(&huart1, USART1);  /* 下游：RCT6 */
    HostUart_Config(&huart2, USART2);  /* 上游：PC */

    HAL_NVIC_SetPriority(USART1_IRQn, 1u, 0u);
    HAL_NVIC_EnableIRQ(USART1_IRQn);
    HAL_NVIC_SetPriority(USART2_IRQn, 1u, 0u);
    HAL_NVIC_EnableIRQ(USART2_IRQn);

    __HAL_UART_CLEAR_OREFLAG(&huart1);
    __HAL_UART_CLEAR_OREFLAG(&huart2);
    (void)HAL_UART_Receive_IT(&huart1, &s_down.rx_byte, 1u);
    (void)HAL_UART_Receive_IT(&huart2, &s_up.rx_byte, 1u);
}

/* ============================ 非阻塞收帧 ============================ */

static int HostLink_Poll(HostLink *link, HostFrame *frame)
{
    uint8_t byte;

    while (HostRing_Pop(&link->ring, &byte) != 0)
    {
        if (HostParser_Feed(&link->parser, byte, frame) != 0)
        {
            return 1;
        }
    }
    return 0;
}

int HostPort_PollUp(HostFrame *frame)
{
    return HostLink_Poll(&s_up, frame);
}

int HostPort_PollDown(HostFrame *frame)
{
    return HostLink_Poll(&s_down, frame);
}

/* ============================ 发送 ============================ */

static void HostLink_Send(HostLink *link, const HostFrame *frame)
{
    uint8_t out[HOST_MAX_PAYLOAD + 7u];
    uint16_t len = HostFrame_Encode(frame, out, (uint16_t)sizeof(out));

    if (len > 0u)
    {
        /* 一帧最长 267 B，115200 下约 23 ms；1000 ms 超时足够 */
        (void)HAL_UART_Transmit(link->huart, out, len, 1000u);
    }
}

void HostPort_SendUp(const HostFrame *frame)
{
    HostLink_Send(&s_up, frame);
}

void HostPort_SendDown(const HostFrame *frame)
{
    HostLink_Send(&s_down, frame);
}
