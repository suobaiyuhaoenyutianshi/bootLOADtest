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
 *
 * 在链路中的角色：
 *   USART2 收 PC 的下行命令（对 C8T6 而言是“上游”），
 *   USART1 收 RCT6 的 ACK（“下游”），发送方向相反。
 *
 * 调用关系：
 *   main → HostPort_Init() → HostUart_GpioInit/HostUart_Config/NVIC/Receive_IT
 *   主循环 → HostPort_PollUp/PollDown → HostLink_Poll → HostParser_Feed
 *   发送   → HostPort_SendUp/SendDown → HostLink_Send → HAL_UART_Transmit
 *
 * 并发模型（单生产者/单消费者）：
 *   USART 中断写 ring.head（生产者），主循环读 ring.head、写 ring.tail；
 *   head/tail 必须 volatile，否则编译器可能把循环条件缓存到寄存器，
 *   导致主循环看不到 ISR 新写入的 head。
 *   uint16_t 在 Cortex-M3 上对齐访问是原子的，因此这个 SPSC 环不需要关中断。
 */

#include "host_port.h"
#include "host_proto.h"

#include <string.h>
#include "stm32f1xx_hal.h"

/* main.c 里的致命错误兜底 */
void Error_Handler(void);

/* 两个方向各 4 KB 环形缓冲：
 *   一个 8 帧窗口最多 8 × 265 = 2120 B，2 KB 会刚好不够；
 *   4 KB 能完整吸收一个窗口，C8T6 的 20 KB RAM 也放得下。
 * 注意容量按“有效字节数 = SIZE-1”使用（head==tail 表示空）。 */
#define HOST_RX_RING_SIZE  4096u

/* 下游 UART 句柄：USART1，PA9(TX)/PA10(RX)，接 RCT6。 */
UART_HandleTypeDef huart1;   /* 下游：RCT6 */
/* 上游 UART 句柄：USART2，PA2(TX)/PA3(RX)，接 PC。 */
UART_HandleTypeDef huart2;   /* 上游：PC */

/* UART 字节环形缓冲（SPSC）：
 *   buf  : 数据区，容量 HOST_RX_RING_SIZE
 *   head : 写指针，只由 UART 中断推进
 *   tail : 读指针，只由主循环推进
 *   head==tail 表示空；(head+1)%SIZE==tail 表示满，满时丢新字节。
 *   volatile 原因见文件头“并发模型”。 */
typedef struct
{
    uint8_t           buf[HOST_RX_RING_SIZE];
    volatile uint16_t head;
    volatile uint16_t tail;
} HostRing;

/* 一个方向的完整链路：UART 句柄 + 环形缓冲 + 解析器 + 中断接收暂存字节。
 * rx_byte 是 HAL_UART_Receive_IT 的单字节目标，ISR 写入、ISR 读取。 */
typedef struct
{
    UART_HandleTypeDef *huart;
    HostRing            ring;
    HostParser          parser;
    uint8_t             rx_byte;
} HostLink;

/* 上游链路：USART2/PC，主循环从中收命令，发送 ACK。 */
static HostLink s_up;    /* USART2 */
/* 下游链路：USART1/RCT6，主循环向它发升级帧，接收 ACK。 */
static HostLink s_down;  /* USART1 */

/* ============================ 环形缓冲 ============================ */

/**
 * @brief 清空环形缓冲（只复位指针，不擦数据）。
 * @param ring 环形缓冲
 * @note 初始化阶段调用；此时中断尚未使能，不存在并发。
 */
static void HostRing_Reset(HostRing *ring)
{
    ring->head = 0u;
    ring->tail = 0u;
}

/* 中断里调用：只写一个字节 */
/**
 * @brief 中断上下文入队 1 字节。
 *
 * @param ring 环形缓冲
 * @param byte 收到的字节
 * @note 单生产者：只由对应 USART 的 RxCplt 中断调用；
 *       满时静默丢弃新字节，依靠上层超时/重传恢复，绝不在此阻塞。
 */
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
/**
 * @brief 主循环上下文出队 1 字节。
 *
 * @param ring 环形缓冲
 * @param byte 输出：取到的字节
 * @retval 1 取到；0 缓冲为空
 * @note 单消费者：只由主循环调用；非阻塞。
 */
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
 *
 * @param huart 触发回调的 UART 句柄（用 Instance 区分 USART1/2）
 * @note 中断上下文，必须短小；此处不做任何阻塞操作。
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
 *
 * @param huart 出错的 UART 句柄
 * @note 中断上下文；HAL 在错误中断里调用，不能阻塞。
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

/**
 * @brief USART1 中断入口（下游 RCT6）。
 * @note 中断上下文；所有实际处理在 HAL_UART_IRQHandler 内完成。
 */
void USART1_IRQHandler(void)
{
    HAL_UART_IRQHandler(&huart1);
}

/**
 * @brief USART2 中断入口（上游 PC）。
 * @note 中断上下文；所有实际处理在 HAL_UART_IRQHandler 内完成。
 */
void USART2_IRQHandler(void)
{
    HAL_UART_IRQHandler(&huart2);
}

/* ============================ 初始化 ============================ */

/**
 * @brief 配置 PA9/PA10（USART1）与 PA2/PA3（USART2）的 GPIO。
 *
 * TX 用复用推挽、高速；RX 用浮空输入，由外部/对端驱动。
 *
 * @note 启动阶段调用，阻塞但极短；只能在主循环前调用。
 */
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

/**
 * @brief 按 115200 8N1 配置并初始化一个 UART。
 *
 * 不启用硬件流控和校验：协议自带 CRC16，PC/RCT6 两端都按 8N1 对接。
 * 采样用 16 倍过采样，配合 72/36 MHz 时钟误差最小。
 *
 * @param huart    HAL UART 句柄（huart1/huart2）
 * @param instance USART1 或 USART2
 * @note 内部 HAL_UART_Init 会短暂阻塞；失败进入 Error_Handler()。
 *       只能在主循环前调用。
 */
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

/**
 * @brief 毫秒时基，转发 HAL_GetTick()。
 * @return 系统毫秒计数
 * @note 只读 SysTick 计数，非阻塞；可与中断并发调用。
 */
uint32_t HostPort_GetTick(void)
{
    return HAL_GetTick();
}

/**
 * @brief 初始化双 UART 传输层。
 *
 * 步骤：
 *   1) 清两个环形缓冲与解析器；
 *   2) 配 PA9/PA10/PA2/PA3；
 *   3) 开 USART1/2 时钟并按 115200 8N1 初始化；
 *   4) NVIC 优先级 1（低于 SysTick），使能中断；
 *   5) 清 ORE 后各挂 1 字节中断接收。
 *
 * @note 启动阶段调用一次；内部有阻塞的 HAL_UART_Init。
 *       必须在 HostCore_Init 之前调用，保证早到字节不丢。
 */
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

    /* 两个 UART 用同一抢占优先级 1；彼此不会嵌套，
     * 且都低于 SysTick 的默认优先级，tick 不会被串口长时间拖住。 */
    HAL_NVIC_SetPriority(USART1_IRQn, 1u, 0u);
    HAL_NVIC_EnableIRQ(USART1_IRQn);
    HAL_NVIC_SetPriority(USART2_IRQn, 1u, 0u);
    HAL_NVIC_EnableIRQ(USART2_IRQn);

    /* 上电时可能残留 ORE，先清再挂接收，避免首个字节就触发错误回调。 */
    __HAL_UART_CLEAR_OREFLAG(&huart1);
    __HAL_UART_CLEAR_OREFLAG(&huart2);
    (void)HAL_UART_Receive_IT(&huart1, &s_down.rx_byte, 1u);
    (void)HAL_UART_Receive_IT(&huart2, &s_up.rx_byte, 1u);
}

/* ============================ 非阻塞收帧 ============================ */

/**
 * @brief 排空一个方向的环形缓冲，直到凑出一帧或缓冲为空。
 *
 * @param link  方向链路（含 ring/parser）
 * @param frame 输出帧
 * @retval 1 解析到一帧；0 缓冲已空且未凑出完整帧
 * @note 主循环调用；每次最多消费当前缓冲中的字节，不会阻塞等待。
 */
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

/**
 * @brief 从上游（PC/USART2）取一帧。
 * @param frame 输出帧
 * @retval 1 取到；0 暂无完整帧
 * @note 非阻塞；只能在主循环调用。
 */
int HostPort_PollUp(HostFrame *frame)
{
    return HostLink_Poll(&s_up, frame);
}

/**
 * @brief 从下游（RCT6/USART1）取一帧。
 * @param frame 输出帧
 * @retval 1 取到；0 暂无完整帧
 * @note 非阻塞；只能在主循环调用。
 */
int HostPort_PollDown(HostFrame *frame)
{
    return HostLink_Poll(&s_down, frame);
}

/* ============================ 发送 ============================ */

/**
 * @brief 编码并阻塞发送一帧。
 *
 * 帧最长 260+7=267 B，115200 8N1 下约 23 ms，1000 ms 超时足够。
 * 发送失败不重试，由 host_core.c 的 START/DATA/END 超时机制兜底。
 *
 * @param link  方向链路（决定用哪个 UART）
 * @param frame 待发送帧
 * @note 阻塞式 HAL_UART_Transmit；只能在主循环调用，不可在 ISR 中调用。
 */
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

/**
 * @brief 向上游（PC/USART2）发送一帧。
 * @param frame 待发送帧
 * @note 阻塞发送；只能在主循环调用。
 */
void HostPort_SendUp(const HostFrame *frame)
{
    HostLink_Send(&s_up, frame);
}

/**
 * @brief 向下游（RCT6/USART1）发送一帧。
 * @param frame 待发送帧
 * @note 阻塞发送；只能在主循环调用。
 */
void HostPort_SendDown(const HostFrame *frame)
{
    HostLink_Send(&s_down, frame);
}
