/**
 * @file    host_core.c
 * @brief   C8T6 板卡上位机的升级状态机（方案 B2：协议感知的 UART 转发）。
 *
 * 数据流：
 *
 *   PC ──START/DATA/END──> C8T6 ──同一套帧──> RCT6 Bootloader
 *   PC <──ACK──────────── C8T6 <──ACK──────── RCT6
 *
 * 为什么要“协议感知”，而不是裸透传：
 *   1. PC 不能无限制发，否则 C8T6 的 2 KB 窗口和 UART 都会溢出；
 *   2. RCT6 的 ACK 必须转给 PC，PC 才知道该继续还是回退；
 *   3. C8T6 自己也算一遍 CRC32，能在转发 END 之前先挡掉坏镜像。
 *
 * 核心策略：
 *   - PC 发满 8 帧（或最后一帧不足 256 B）后，C8T6 把这 8 帧转发给 RCT6；
 *   - RCT6 回 ACK(next_seq)，C8T6 再 ACK 给 PC；
 *   - 目标回 NACK(SEQ) 时，C8T6 从 next_seq 对应的窗口位置重发；
 *   - 目标超时，C8T6 发 PING 问 next_seq；重试 3 次仍失败才告诉 PC 出错。
 */

#include "host.h"
#include "host_port.h"
#include "host_proto.h"

#include <string.h>

/* ============================ 会话状态 ============================ */
static HostState s_state;

static uint32_t s_total_len;        /* START 声明的 App 总长度 */
static uint16_t s_up_next_seq;      /* 期待 PC 发的下一个 seq */
static uint16_t s_up_acked_seq;     /* 已经被 RCT6 确认到的 seq（回退基准） */
static uint16_t s_window_start_seq; /* 当前窗口第一帧的 seq */

static HostChunk s_window[HOST_WINDOW]; /* 只缓存一个窗口：8 × 256 B */
static uint8_t   s_window_count;

static uint32_t s_crc32;            /* 边转发边算的整包 CRC32 */
static uint8_t  s_started;          /* 目标已经接受 START */

static uint32_t s_last_up_ms;       /* 上一次收到 PC 帧的时间 */
static uint32_t s_last_down_ms;     /* 上一次给 RCT6 发帧的时间 */
static uint8_t  s_retry;

/* ============================ 小工具 ============================ */
static uint16_t HostCore_ReadLe16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t HostCore_ReadLe32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void HostCore_WriteLe16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void HostCore_WriteLe32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

/* 给 PC 回 ACK/NACK */
static void HostCore_AckUp(uint8_t status, uint16_t next_seq)
{
    HostFrame frame;

    memset(&frame, 0, sizeof(frame));
    frame.cmd = HOST_CMD_ACK;
    frame.len = 3u;
    frame.payload[0] = status;
    HostCore_WriteLe16(&frame.payload[1], next_seq);
    HostPort_SendUp(&frame);
}

/* 给 RCT6 发一个无参数/小参数命令 */
static void HostCore_SendDownCmd(uint8_t cmd, const uint8_t *payload, uint16_t len)
{
    HostFrame frame;

    memset(&frame, 0, sizeof(frame));
    frame.cmd = cmd;
    frame.len = len;
    if ((payload != NULL) && (len > 0u))
    {
        memcpy(frame.payload, payload, len);
    }
    HostPort_SendDown(&frame);
}

/* ============================ 下游：RCT6 ============================ */

static void HostCore_SendStartDown(void)
{
    uint8_t payload[4];

    HostCore_WriteLe32(payload, s_total_len);
    HostCore_SendDownCmd(HOST_CMD_START, payload, 4u);
}

static void HostCore_SendEndDown(uint32_t crc32)
{
    uint8_t payload[4];

    HostCore_WriteLe32(payload, crc32);
    HostCore_SendDownCmd(HOST_CMD_END, payload, 4u);
}

static void HostCore_SendPingDown(void)
{
    HostCore_SendDownCmd(HOST_CMD_PING, NULL, 0u);
}

static void HostCore_SendDataDown(const HostChunk *chunk)
{
    HostFrame frame;

    memset(&frame, 0, sizeof(frame));
    frame.cmd = HOST_CMD_DATA;
    frame.len = (uint16_t)(2u + chunk->len);
    HostCore_WriteLe16(&frame.payload[0], chunk->seq);
    memcpy(&frame.payload[2], chunk->data, chunk->len);
    HostPort_SendDown(&frame);
}

/**
 * @brief 把当前窗口的 7~8 帧连续发给 RCT6。
 *
 * 注意：这里只“发”，不等待；ACK 由 HostCore_OnDownFrame() 处理，
 * 所以主循环不会被卡住。
 */
static void HostCore_SendWindow(void)
{
    if (s_window_count == 0u)
    {
        return;
    }

    for (uint8_t i = 0; i < s_window_count; i++)
    {
        HostCore_SendDataDown(&s_window[i]);
    }

    s_state = HOST_ST_WAIT_DATA_ACK;
    s_last_down_ms = HostPort_GetTick();
    s_retry = 0u;
}

/**
 * @brief 目标只确认到 seq 时，从窗口中间重发。
 *
 * @return 1=重发成功；0=seq 不在当前窗口，无法重发
 */
static int HostCore_ResendFrom(uint16_t seq)
{
    uint16_t window_end = (uint16_t)(s_window_start_seq + s_window_count);
    uint16_t index;

    if ((seq < s_window_start_seq) || (seq >= window_end))
    {
        return 0;
    }

    index = (uint16_t)(seq - s_window_start_seq);
    for (uint16_t i = index; i < s_window_count; i++)
    {
        HostCore_SendDataDown(&s_window[i]);
    }

    s_state = HOST_ST_WAIT_DATA_ACK;
    s_last_down_ms = HostPort_GetTick();
    s_retry = 0u; /* 目标给了新序号，重试计数重新开始 */
    return 1;
}

/* ============================ 上游：PC ============================ */

static void HostCore_ResetSession(void)
{
    s_total_len = 0u;
    s_up_next_seq = 0u;
    s_up_acked_seq = 0u;
    s_window_start_seq = 0u;
    s_window_count = 0u;
    s_crc32 = HostCrc32Start();
    s_started = 0u;
    s_retry = 0u;
}

static void HostCore_HandleStart(const HostFrame *frame)
{
    uint32_t app_len;

    if (frame->len != 4u)
    {
        HostCore_AckUp(HOST_ERR_LEN, s_up_next_seq);
        return;
    }

    /* PC 重发 START：只有“本次会话仍在进行”时才直接回 ACK；
     * DONE/ERROR 后的 START 应当重新走一遍，不能假装成功。 */
    if ((s_started != 0u) &&
        ((s_state == HOST_ST_WAIT_START_ACK) ||
         (s_state == HOST_ST_COLLECT) ||
         (s_state == HOST_ST_WAIT_DATA_ACK) ||
         (s_state == HOST_ST_WAIT_END_ACK)))
    {
        HostCore_AckUp(HOST_OK, 0u);
        return;
    }

    /* 正在等目标回 START ACK 时，重复 START 只忽略，不重复转发 */
    if (s_state == HOST_ST_WAIT_START_ACK)
    {
        return;
    }

    if ((s_state != HOST_ST_IDLE) && (s_state != HOST_ST_ERROR) &&
        (s_state != HOST_ST_DONE))
    {
        HostCore_AckUp(HOST_ERR_STATE, s_up_next_seq);
        return;
    }

    app_len = HostCore_ReadLe32(&frame->payload[0]);
    if ((app_len == 0u) || (app_len > HOST_APP_MAX_SIZE))
    {
        HostCore_AckUp(HOST_ERR_LEN, 0u);
        return;
    }

    HostCore_ResetSession();
    s_total_len = app_len;
    s_state = HOST_ST_WAIT_START_ACK;
    s_last_down_ms = HostPort_GetTick();
    HostCore_SendStartDown();
}

static void HostCore_HandleData(const HostFrame *frame)
{
    uint16_t seq;
    uint16_t data_len;

    if (frame->len < 2u)
    {
        HostCore_AckUp(HOST_ERR_LEN, s_up_next_seq);
        return;
    }

    if (s_state != HOST_ST_COLLECT)
    {
        HostCore_AckUp(HOST_ERR_STATE, s_up_acked_seq);
        return;
    }

    seq = HostCore_ReadLe16(&frame->payload[0]);
    data_len = (uint16_t)(frame->len - 2u);

    if ((data_len == 0u) || (data_len > HOST_CHUNK))
    {
        HostCore_AckUp(HOST_ERR_LEN, s_up_next_seq);
        return;
    }

    /* PC 重发旧帧：只回“目标已确认的位置”，不要重复入窗 */
    if (seq < s_up_next_seq)
    {
        HostCore_AckUp(HOST_OK, s_up_acked_seq);
        return;
    }
    if (seq != s_up_next_seq)
    {
        HostCore_AckUp(HOST_ERR_SEQ, s_up_next_seq);
        return;
    }
    if (s_window_count >= HOST_WINDOW)
    {
        HostCore_AckUp(HOST_ERR_STATE, s_up_acked_seq);
        return;
    }

    if (s_window_count == 0u)
    {
        s_window_start_seq = seq;
    }

    {
        HostChunk *chunk = &s_window[s_window_count];

        chunk->seq = seq;
        chunk->len = data_len;
        if (data_len > 0u)
        {
            memcpy(chunk->data, &frame->payload[2], data_len);
        }
    }

    s_crc32 = HostCrc32Update(s_crc32, &frame->payload[2], data_len);
    s_up_next_seq++;
    s_window_count++;
    s_last_up_ms = HostPort_GetTick();

    /* 窗口满 8 帧，或这一帧不足 256 B（最后一帧），立即转发 */
    if ((s_window_count >= HOST_WINDOW) || (data_len < HOST_CHUNK))
    {
        HostCore_SendWindow();
    }
}

static void HostCore_HandleEnd(const HostFrame *frame)
{
    uint32_t want_crc;

    if (frame->len != 4u)
    {
        HostCore_AckUp(HOST_ERR_LEN, s_up_next_seq);
        return;
    }
    if (s_state != HOST_ST_COLLECT)
    {
        HostCore_AckUp(HOST_ERR_STATE, s_up_acked_seq);
        return;
    }
    /* PC 应该等上一个窗口 ACK 后才发 END；窗口没清空说明顺序不对 */
    if (s_window_count != 0u)
    {
        HostCore_AckUp(HOST_ERR_STATE, s_up_acked_seq);
        return;
    }

    want_crc = HostCore_ReadLe32(&frame->payload[0]);
    if (HostCrc32Finish(s_crc32) != want_crc)
    {
        /* C8T6 先在本地挡一次坏镜像，避免把坏 END 转给 RCT6 */
        HostCore_AckUp(HOST_ERR_VERIFY, s_up_acked_seq);
        s_state = HOST_ST_ERROR;
        return;
    }

    s_state = HOST_ST_WAIT_END_ACK;
    s_last_down_ms = HostPort_GetTick();
    s_retry = 0u;
    HostCore_SendEndDown(want_crc);
}

static void HostCore_HandlePing(void)
{
    /* START 阶段还没确认目标，不能假装 ACK OK */
    if (s_state == HOST_ST_WAIT_START_ACK)
    {
        HostCore_AckUp(HOST_ERR_STATE, 0u);
        return;
    }

    /* 告诉 PC 目标已经确认到哪里；PC 会从这里回退 */
    HostCore_AckUp(HOST_OK, s_up_acked_seq);
}

/* ============================ 帧分发 ============================ */

void HostCore_OnUpFrame(const HostFrame *frame)
{
    switch (frame->cmd)
    {
    case HOST_CMD_START:
        HostCore_HandleStart(frame);
        break;
    case HOST_CMD_DATA:
        HostCore_HandleData(frame);
        break;
    case HOST_CMD_END:
        HostCore_HandleEnd(frame);
        break;
    case HOST_CMD_PING:
        HostCore_HandlePing();
        break;
    case HOST_CMD_ABORT:
        HostCore_SendDownCmd(HOST_CMD_ABORT, NULL, 0u);
        HostCore_AckUp(HOST_OK, 0u);
        HostCore_ResetSession();
        s_state = HOST_ST_IDLE;
        break;
    default:
        HostCore_AckUp(HOST_ERR_STATE, s_up_acked_seq);
        break;
    }
}

void HostCore_OnDownFrame(const HostFrame *frame)
{
    uint8_t status;
    uint16_t next_seq;
    uint16_t window_end;

    if ((frame->cmd != HOST_CMD_ACK) || (frame->len < 3u))
    {
        return;
    }

    status = frame->payload[0];
    next_seq = HostCore_ReadLe16(&frame->payload[1]);

    switch (s_state)
    {
    case HOST_ST_WAIT_START_ACK:
        if ((status == HOST_OK) || (status == HOST_ERR_STATE))
        {
            /* ERR_STATE 可能是上一次 START 的 ACK 丢了，目标已经在 RECV；
             * 对上位机来说，效果等同于 START 成功。 */
            s_started = 1u;
            s_state = HOST_ST_COLLECT;
            s_up_acked_seq = 0u;
            HostCore_AckUp(HOST_OK, 0u);
        }
        else
        {
            HostCore_AckUp(status, 0u);
            s_state = HOST_ST_ERROR;
        }
        break;

    case HOST_ST_WAIT_DATA_ACK:
        window_end = (uint16_t)(s_window_start_seq + s_window_count);

        if ((status == HOST_OK) && (next_seq == window_end))
        {
            /* 目标确认整个窗口：再 ACK 给 PC，PC 才会发下一窗口 */
            s_up_acked_seq = window_end;
            HostCore_AckUp(HOST_OK, window_end);
            s_window_count = 0u;
            s_state = HOST_ST_COLLECT;
            s_last_up_ms = HostPort_GetTick();
        }
        else if ((next_seq >= s_window_start_seq) && (next_seq < window_end))
        {
            /* 目标只确认到中间：从 next_seq 重发 */
            (void)HostCore_ResendFrom(next_seq);
        }
        else
        {
            HostCore_AckUp(status, s_up_acked_seq);
            s_state = HOST_ST_ERROR;
        }
        break;

    case HOST_ST_WAIT_END_ACK:
        if (status == HOST_OK)
        {
            HostCore_AckUp(HOST_OK, s_up_next_seq);
            s_state = HOST_ST_DONE;
        }
        else
        {
            HostCore_AckUp(status, s_up_next_seq);
            s_state = HOST_ST_ERROR;
        }
        break;

    default:
        break;
    }
}

/* ============================ 主循环任务 ============================ */

void HostCore_Init(void)
{
    HostCore_ResetSession();
    s_state = HOST_ST_IDLE;
    s_last_up_ms = HostPort_GetTick();
    s_last_down_ms = s_last_up_ms;
}

void HostCore_Task(void)
{
    HostFrame frame;
    uint32_t now = HostPort_GetTick();

    /* 1. 收 PC 的帧；收到 DATA 就入窗口 */
    while (HostPort_PollUp(&frame) != 0)
    {
        HostCore_OnUpFrame(&frame);
    }

    /* 2. 收 RCT6 的 ACK；更新窗口/回退/完成 */
    while (HostPort_PollDown(&frame) != 0)
    {
        HostCore_OnDownFrame(&frame);
    }

    /* 3. PC 发完 8 帧后不会发“窗口结束”标记，
     *    用 20 ms 帧间间隔判断这一窗口已经发完。 */
    if ((s_state == HOST_ST_COLLECT) && (s_window_count > 0u) &&
        ((now - s_last_up_ms) >= HOST_WINDOW_GAP_MS))
    {
        HostCore_SendWindow();
    }

    /* 4. START 超时：重发 START；多次失败才告诉 PC */
    if ((s_state == HOST_ST_WAIT_START_ACK) &&
        ((now - s_last_down_ms) >= HOST_START_TIMEOUT_MS))
    {
        if (s_retry < HOST_START_RETRY_MAX)
        {
            s_retry++;
            s_last_down_ms = now;
            HostCore_SendStartDown();
        }
        else
        {
            HostCore_AckUp(HOST_ERR_STATE, 0u);
            s_state = HOST_ST_ERROR;
        }
    }

    /* 5. DATA 窗口超时：先 PING 问目标期望 seq，再等 ACK；
     *    ACK 到达后 HostCore_OnDownFrame() 会从 next_seq 重发。 */
    if ((s_state == HOST_ST_WAIT_DATA_ACK) &&
        ((now - s_last_down_ms) >= HOST_DATA_TIMEOUT_MS))
    {
        if (s_retry < HOST_DATA_RETRY_MAX)
        {
            s_retry++;
            s_last_down_ms = now;
            HostCore_SendPingDown();
        }
        else
        {
            HostCore_AckUp(HOST_ERR_STATE, s_up_acked_seq);
            s_state = HOST_ST_ERROR;
        }
    }

    /* 6. END 超时：目标可能已经跳 App，ACK 丢失；只能报错，
     *    不能假装成功，否则 PC 会以为升级完成。 */
    if ((s_state == HOST_ST_WAIT_END_ACK) &&
        ((now - s_last_down_ms) >= HOST_END_TIMEOUT_MS))
    {
        HostCore_AckUp(HOST_ERR_STATE, s_up_next_seq);
        s_state = HOST_ST_ERROR;
    }
}
