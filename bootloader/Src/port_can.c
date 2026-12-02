/**
 * @file    port_can.c
 * @brief   CAN 传输层：CAN1 500 kbps + FIFO0 中断 + 8 字节帧拆装。
 *
 * 为什么 CAN 版最麻烦的是“装不下”：
 *   经典 CAN 一帧只有 8 字节，而升级协议需要 CMD + 16 位序号 + 数据。
 *   本文件的映射规则：
 *
 *   START: byte0=0x01, byte2..5 = app_len(LE)
 *   END  : byte0=0x03, byte2..5 = app_crc32(LE)
 *   DATA : byte0=0x02, byte1..2 = seq(LE), byte3..7 = 5 字节固件数据
 *   ACK  : byte0=0x81, byte1 = status, byte2..3 = next_seq(LE)
 *
 * 为什么序号用 2 字节，而不是 1 字节：
 *   App 最大 238 KB，每帧 5 字节，约 4.8 万帧；
 *   8 位序号会在 255 处回绕，和 Boot 里的 16 位期望序号对不上。
 *   用 2 字节序号后，UART/CAN 可以共用同一个 uint16_t 状态机。
 *
 * 硬件：
 *   PA11 = CAN1_RX（输入浮空）
 *   PA12 = CAN1_TX（复用推挽）
 *   外接收发器 + 120 Ω 终端 + 共地，至少两个节点才能 ACK。
 *
 * 逻辑主线：
 *   CAN1 RX0 中断 -> HAL_CAN_RxFifo0MsgPendingCallback() 把 8 字节翻成
 *   BootFrame -> 软件 8 帧环形缓冲 -> BootCore_Task() 调 Poll() 取走
 *   -> BootCore_SendAck() 调 Send() 拆回 8 字节 CAN 帧发回上位机。
 */

#include "boot_port.h"

#include <string.h>
#include "stm32f1xx_hal.h"

CAN_HandleTypeDef hcan;

/* 8 帧的软件环形缓冲：
 *   CAN 硬件 FIFO0 只有 3 帧深；
 *   Boot 在写 Flash 的 20~40 ms 里不能及时取走，
 *   所以中断先把帧搬进这个 8 帧缓冲，主循环再慢慢处理。
 *   一个 BootFrame 约 264 字节，8 个约 2.1 KB RAM。 */
#define CAN_RX_RING_SIZE  8u

static BootFrame s_ring[CAN_RX_RING_SIZE];
static volatile uint8_t s_head;
static volatile uint8_t s_tail;

/* 可见性说明（为什么 head/tail 必须 volatile）：
 *   - s_head 只由 CAN 中断（HAL_CAN_RxFifo0MsgPendingCallback）写，
 *     主循环通过 CanRingPop() 读；不 volatile 时编译器可能把旧值缓存在
 *     寄存器，主循环永远看不到“有新帧”；
 *   - s_tail 只由主循环写，中断读它来判断“缓冲是否已满”；不 volatile 时
 *     中断可能看到旧的 tail，误判满而丢帧；
 *   - s_ring 存数据本体（中断写、主循环读），靠 head/tail 的 volatile
 *     发布顺序保证单生产者/单消费者可用。
 *   uint8_t 在 M3 上单次读写原子，所以这里不需要临界区。 */

/**
 * @brief 把一帧放进软件环形缓冲。
 *
 * 单生产者（CAN 中断）/单消费者（主循环）。
 * 缓冲满时丢新帧：上位机等不到 ACK 会 PING/重传。
 *
 * @param frame 待入队的帧（调用者栈上的临时变量，函数内做值拷贝）
 * @retval 无
 * @note 中断上下文调用：只做结构体拷贝和 head 推进，不阻塞、不打印；
 *       满时静默丢弃，由上位机重传兜底。
 */
static void CanRingPush(const BootFrame *frame)
{
    uint8_t next = (uint8_t)((s_head + 1u) % CAN_RX_RING_SIZE);

    if (next != s_tail)
    {
        s_ring[s_head] = *frame;
        s_head = next;
    }
}

/**
 * @brief 从软件环形缓冲取一帧。
 *
 * @param frame 输出帧
 *
 * @retval 1=取到；0=缓冲为空
 * @note 只由主循环调用；不加锁，依赖 s_head/s_tail 的 volatile 可见性。
 */
static int CanRingPop(BootFrame *frame)
{
    if (s_tail == s_head)
    {
        return 0;
    }
    *frame = s_ring[s_tail];
    s_tail = (uint8_t)((s_tail + 1u) % CAN_RX_RING_SIZE);
    return 1;
}

/**
 * @brief FIFO0 收到新帧中断：把 8 字节 CAN 帧翻译成 BootFrame。
 *
 * 必须 while 读到空：
 *   HAL_CAN_GetRxMessage 一次只释放一个 FIFO 单元；
 *   只读一帧就退出，FIFO 里剩余的帧会让中断反复触发。
 *
 * 只接受：
 *   - 标准帧（IDE=CAN_ID_STD）
 *   - ID = BOOT_CAN_HOST_ID（0x7E0）
 *   - DLC >= 1
 * 其他帧（总线上的电机报文等）直接忽略。
 *
 * @param hcan_ptr HAL 传入的 CAN 句柄（只处理 CAN1）
 * @retval 无
 * @note 中断上下文：只做 8 字节翻译和入队，不解析协议、不写 Flash、
 *       不发送 ACK；必须保持极短。
 */
void HAL_CAN_RxFifo0MsgPendingCallback(CAN_HandleTypeDef *hcan_ptr)
{
    CAN_RxHeaderTypeDef rx;
    uint8_t data[8];

    while (HAL_CAN_GetRxFifoFillLevel(hcan_ptr, CAN_RX_FIFO0) > 0u)
    {
        if (HAL_CAN_GetRxMessage(hcan_ptr, CAN_RX_FIFO0, &rx, data) != HAL_OK)
        {
            continue;
        }
        if ((rx.IDE != CAN_ID_STD) || (rx.StdId != BOOT_CAN_HOST_ID) || (rx.DLC == 0u))
        {
            continue;
        }

        {
            BootFrame frame;

            memset(&frame, 0, sizeof(frame));
            frame.cmd = data[0];

            switch (frame.cmd)
            {
            case BOOT_CMD_START:
            case BOOT_CMD_END:
                /* START/END 只在 byte2..5 放一个 32 位值：
                 * START 是 app_len，END 是 app_crc32。
                 * byte1 预留（当前不用），byte6/7 补 0；PC 端统一按 8 字节
                 * 整帧构造，空闲字节填 0，这样解析偏移固定。 */
                if (rx.DLC < 6u)
                {
                    continue;
                }
                frame.len = 4u;
                frame.payload[0] = data[2];
                frame.payload[1] = data[3];
                frame.payload[2] = data[4];
                frame.payload[3] = data[5];
                break;

            case BOOT_CMD_DATA:
                /* DATA: byte1..2=seq，byte3..7=数据。
                 * frame.payload 仍按 UART 版的格式拼：seq(2)+data，
                 * 这样 BootCore 完全不用知道底层是 CAN。
                 * 3 = CMD(1) + seq(2)，DLC-3 就是本帧有效数据字节数。 */
                if (rx.DLC < 3u)
                {
                    continue;
                }
                frame.len = (uint16_t)(2u + (uint16_t)(rx.DLC - 3u));
                frame.payload[0] = data[1];
                frame.payload[1] = data[2];
                if (rx.DLC > 3u)
                {
                    memcpy(&frame.payload[2], &data[3], (uint32_t)(rx.DLC - 3u));
                }
                break;

            case BOOT_CMD_ABORT:
            case BOOT_CMD_PING:
                frame.len = 0u;
                break;

            default:
                continue;
            }

            CanRingPush(&frame);
        }
    }
}

/**
 * @brief CAN1 RX0 中断入口。
 *
 * @param 无
 * @retval 无
 * @note 中断上下文：只做 HAL 分发，业务逻辑在回调里。
 */
void CAN1_RX0_IRQHandler(void)
{
    HAL_CAN_IRQHandler(&hcan);
}

/**
 * @brief CAN 错误回调：Bus-Off 时软件恢复。
 *
 * AutoBusOff=ENABLE 时硬件通常会自动恢复；
 * 这里再 Stop/Start 一次，保证状态机回到 LISTENING。
 * 真正的 Bus-Off 原因通常是：H/L 接反、终端电阻缺失、
 * 双方波特率不一致、只有一个节点没有 ACK。
 *
 * @param hcan_ptr HAL 传入的 CAN 句柄
 * @retval 无
 * @note 中断上下文：只做 Stop/Start/ResetError 这类寄存器操作，
 *       不打印日志（日志是阻塞的），避免中断过长。
 */
void HAL_CAN_ErrorCallback(CAN_HandleTypeDef *hcan_ptr)
{
    uint32_t error = HAL_CAN_GetError(hcan_ptr);

    if ((error & HAL_CAN_ERROR_BOF) != 0u)
    {
        (void)HAL_CAN_Stop(hcan_ptr);
        (void)HAL_CAN_Start(hcan_ptr);
        (void)HAL_CAN_ResetError(hcan_ptr);
    }
}

/**
 * @brief 初始化 CAN1：GPIO、位定时、过滤器、启动、FIFO0 中断。
 *
 * 位定时（APB1 = 36 MHz）：
 *   500 kbps: PSC=9, BS1=5, BS2=2 -> 36/9/(1+5+2)=0.5 Mbps
 *   1 Mbps  : PSC=4, BS1=5, BS2=3 -> 36/4/(1+5+3)=1 Mbps
 * 采样点分别是 75% 和 66.7%，台架上都能通。
 *
 * @param 无
 * @retval 无（初始化失败只打印日志，不返回错误码；上层会因收不到帧而超时）
 * @note 只能在 main 初始化阶段调用；HAL_CAN_Init/Start 内部有等待，
 *       属于阻塞操作，不能进中断。
 */
static void BootPortCan_Init(void)
{
    GPIO_InitTypeDef gpio = {0};
    CAN_FilterTypeDef filter = {0};

    s_head = 0u;   /* 软件环形缓冲写位置归零 */
    s_tail = 0u;   /* 软件环形缓冲读位置归零 */

    __HAL_RCC_CAN1_CLK_ENABLE();   /* 开 CAN1 时钟 */
    __HAL_RCC_GPIOA_CLK_ENABLE();  /* PA11/PA12 属于 GPIOA */

    /* PA11 = CAN1_RX（输入浮空），PA12 = CAN1_TX（复用推挽） */
    gpio.Pin = GPIO_PIN_11;
    gpio.Mode = GPIO_MODE_INPUT;
    gpio.Pull = GPIO_NOPULL;
    HAL_GPIO_Init(GPIOA, &gpio);

    gpio.Pin = GPIO_PIN_12;
    gpio.Mode = GPIO_MODE_AF_PP;
    gpio.Speed = GPIO_SPEED_FREQ_HIGH;
    HAL_GPIO_Init(GPIOA, &gpio);

    hcan.Instance = CAN1;
#if (BOOT_CAN_BITRATE_KBPS == 1000)
    hcan.Init.Prescaler = 4u;      /* 36 MHz / 4 / 9 = 1 Mbps */
    hcan.Init.TimeSeg1 = CAN_BS1_5TQ;
    hcan.Init.TimeSeg2 = CAN_BS2_3TQ;
#else
    hcan.Init.Prescaler = 9u;      /* 36 MHz / 9 / 8 = 500 kbps */
    hcan.Init.TimeSeg1 = CAN_BS1_5TQ;
    hcan.Init.TimeSeg2 = CAN_BS2_2TQ;
#endif
    hcan.Init.SyncJumpWidth = CAN_SJW_1TQ;
    hcan.Init.Mode = CAN_MODE_NORMAL;
    hcan.Init.TimeTriggeredMode = DISABLE;
    hcan.Init.AutoBusOff = ENABLE;          /* Bus-Off 后允许硬件恢复 */
    hcan.Init.AutoWakeUp = DISABLE;
    hcan.Init.AutoRetransmission = ENABLE;  /* 发送失败自动重传 */
    hcan.Init.ReceiveFifoLocked = DISABLE;
    hcan.Init.TransmitFifoPriority = DISABLE;

    if (HAL_CAN_Init(&hcan) != HAL_OK)
    {
        BootLog_Str("CAN init failed\r\n");
        return;
    }

    /* 32 位掩码过滤器：只收标准帧 ID = BOOT_CAN_HOST_ID。
     *
     * F1 的过滤器寄存器里，标准 ID 位于 bit31..21；
     * HAL 的 FilterIdHigh/Low 只是把这个 32 位值拆成两半，
     * 所以这里要自己左移 21 位，不能直接写 0x7E0。 */
    {
        uint32_t id_reg = ((uint32_t)BOOT_CAN_HOST_ID << 21);
        uint32_t mask_reg = ((uint32_t)0x7FFu << 21);

        filter.FilterBank = 0u;
        filter.FilterMode = CAN_FILTERMODE_IDMASK;
        filter.FilterScale = CAN_FILTERSCALE_32BIT;
        filter.FilterIdHigh = (uint16_t)(id_reg >> 16);
        filter.FilterIdLow = (uint16_t)(id_reg & 0xFFFFu);
        filter.FilterMaskIdHigh = (uint16_t)(mask_reg >> 16);
        filter.FilterMaskIdLow = (uint16_t)(mask_reg & 0xFFFFu);
        filter.FilterFIFOAssignment = CAN_FILTER_FIFO0;
        filter.FilterActivation = ENABLE;
        filter.SlaveStartFilterBank = 14u; /* F103 单 CAN，无实际作用 */
    }

    if (HAL_CAN_ConfigFilter(&hcan, &filter) != HAL_OK)
    {
        BootLog_Str("CAN filter failed\r\n");
        return;
    }
    if (HAL_CAN_Start(&hcan) != HAL_OK)
    {
        BootLog_Str("CAN start failed\r\n");
        return;
    }

    /* 先 Start 再开中断，避免 Start 过程中的状态变化触发误回调 */
    (void)HAL_CAN_ActivateNotification(&hcan, CAN_IT_RX_FIFO0_MSG_PENDING);
    HAL_NVIC_SetPriority(CAN1_RX0_IRQn, 1u, 0u);
    HAL_NVIC_EnableIRQ(CAN1_RX0_IRQn);
}

/**
 * @brief 非阻塞取一帧。
 *
 * @param frame 输出帧
 * @retval 1=取到；0=软件环形缓冲为空
 * @note 只由主循环调用；不访问 CAN 寄存器，不阻塞。
 */
static int BootPortCan_Poll(BootFrame *frame)
{
    return CanRingPop(frame);
}

/**
 * @brief 发送一帧。
 *
 * 设备只主动发 ACK：
 *   ACK 固定 4 字节：CMD_ACK + status + next_seq(LE)
 *
 * 发送前最多等 10 ms 空邮箱；三个邮箱都满说明总线异常/没有 ACK，
 * 直接放弃，让上位机超时后 PING/重传。
 *
 * @param frame 待发送的帧（当前只有 ACK 会走到这里）
 * @retval 无（等不到空邮箱或投递失败都静默返回）
 * @note 最多阻塞 10 ms 等空邮箱；只能在主循环调用，绝不能在中断里调用。
 */
static void BootPortCan_Send(const BootFrame *frame)
{
    CAN_TxHeaderTypeDef tx = {0};
    uint8_t data[8] = {0};
    uint32_t mailbox = 0u;
    uint32_t start_ms = HAL_GetTick();   /* 记录开始等邮箱的时刻 */

    /* 等一个空发送邮箱；最多等 10 ms。
     * 三个邮箱都满说明总线异常/没有节点 ACK，直接放弃这次发送，
     * 让上位机超时后 PING/重传，绝不能在 Boot 里死等。 */
    while (HAL_CAN_GetTxMailboxesFreeLevel(&hcan) == 0u)
    {
        if ((HAL_GetTick() - start_ms) > 10u)
        {
            return;
        }
    }

    tx.StdId = BOOT_CAN_DEV_ID;   /* 0x7E1：MCU -> PC */
    tx.IDE = CAN_ID_STD;          /* 标准帧，11 位 ID */
    tx.RTR = CAN_RTR_DATA;        /* 数据帧，不是远程帧 */
    tx.TransmitGlobalTime = DISABLE;   /* 不使用时间戳 */

    if ((frame->cmd == BOOT_CMD_ACK) && (frame->len >= 3u))
    {
        data[0] = BOOT_CMD_ACK;
        data[1] = frame->payload[0];  /* status */
        data[2] = frame->payload[1];  /* next_seq 低字节 */
        data[3] = frame->payload[2];  /* next_seq 高字节 */
        tx.DLC = 4u;
    }
    else
    {
        /* 预留：目前设备只发 ACK，其他命令若以后要发，
         * 按 CMD + payload 直接装，最多 7 字节。 */
        uint16_t len = frame->len;

        if (len > 7u)
        {
            len = 7u;
        }
        data[0] = frame->cmd;
        memcpy(&data[1], frame->payload, len);
        tx.DLC = (uint8_t)(len + 1u);
    }

    /* 投递到发送邮箱；是否真的发出去由 CAN 硬件负责。
     * 返回值这里不处理，失败就等上位机超时重传。 */
    (void)HAL_CAN_AddTxMessage(&hcan, &tx, data, &mailbox);
}

/* boot_can 目标链接本文件；boot_uart 链接 port_uart.c */
const BootPort g_bootPort =
{
    .Init = BootPortCan_Init,   /* 配 GPIO/位定时/过滤器/中断 */
    .Poll = BootPortCan_Poll,   /* 从软件 8 帧缓冲取一帧 */
    .Send = BootPortCan_Send    /* 把 BootFrame 拆成 8 字节 CAN 帧 */
};
