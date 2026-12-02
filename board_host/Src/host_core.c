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
 *
 * 调用关系：
 *   HostCore_Task()（主循环，每 1 ms）
 *     ├─ HostPort_PollUp()   → HostCore_OnUpFrame()   → HandleStart/Data/End/Ping
 *     ├─ HostPort_PollDown() → HostCore_OnDownFrame() → 窗口确认/回退/完成
 *     └─ 超时检查 → SendStartDown/SendPingDown/AckUp(ERROR)
 *   所有下游发送最终走 HostPort_SendDown()，上游应答走 HostPort_SendUp()。
 *
 * 并发说明：
 *   本文件所有状态变量只被主循环读写；UART 中断只写 port_uart.c 的环形缓冲，
 *   因此这里不需要关中断或临界区。s_state 等变量也无需 volatile。
 */

#include "host.h"
#include "host_port.h"
#include "host_proto.h"

#include <string.h>

/* ============================ 会话状态 ============================ */
/* 当前升级会话状态；只有 HostCore_* 主循环函数会写，
 * 用来决定是否接受 START/DATA/END 以及如何处理超时。 */
static HostState s_state;

/* 会话进度变量（只有主循环读写）：
 *   s_total_len         START 声明的 App 总长度（4 字节 LE）
 *   s_up_next_seq       期待 PC 发的下一个 seq，做发送方向连续性检查
 *   s_up_acked_seq      已经被 RCT6 确认到的 seq，回退基准，会回给 PC
 *   s_window_start_seq  当前窗口第一帧的 seq，用于把 ACK 的 next_seq 映射成窗口下标 */
static uint32_t s_total_len;        /* START 声明的 App 总长度 */
static uint16_t s_up_next_seq;      /* 期待 PC 发的下一个 seq */
static uint16_t s_up_acked_seq;     /* 已经被 RCT6 确认到的 seq（回退基准） */
static uint16_t s_window_start_seq; /* 当前窗口第一帧的 seq */

/* 只缓存一个窗口：8 帧 × 每帧 256 B = 2 KB。
 * s_window_count 为 0 表示窗口空；达到 8 或遇到短帧就整窗转发。 */
static HostChunk s_window[HOST_WINDOW]; /* 只缓存一个窗口：8 × 256 B */
static uint8_t   s_window_count;

/* s_crc32：边转发边算的整包 CRC32，收 DATA 时 Update，
 *          收 END 时 Finish 后与 PC 的 CRC 比较；每次 START 重置为 0xFFFFFFFF。
 * s_started：目标是否已经接受 START；1=已进入传输阶段，
 *          用于区分“重复 START”与“DONE/ERROR 后重新开始”。 */
static uint32_t s_crc32;            /* 边转发边算的整包 CRC32 */
static uint8_t  s_started;          /* 目标已经接受 START */

/* 时间戳（HAL 毫秒）：
 *   s_last_up_ms   上一次收到 PC 帧的时间，用于 20 ms 帧间间隔判窗口结束
 *   s_last_down_ms 上一次给 RCT6 发帧的时间，START/DATA/END 超时都基于它
 *   s_retry        当前阶段已重试次数，每次新窗口/目标给出新序号时清零 */
static uint32_t s_last_up_ms;       /* 上一次收到 PC 帧的时间 */
static uint32_t s_last_down_ms;     /* 上一次给 RCT6 发帧的时间 */
static uint8_t  s_retry;

/* ============================ 小工具 ============================ */
/**
 * @brief 从字节流读取小端 16 位（协议所有多字节字段都是 LE）。
 * @param p 指向 2 字节缓冲区
 * @return p[0] | p[1]<<8
 * @note 纯计算、非阻塞；不检查指针，调用者保证缓冲区有效。
 */
static uint16_t HostCore_ReadLe16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

/**
 * @brief 从字节流读取小端 32 位（app_len / app_crc32）。
 * @param p 指向 4 字节缓冲区
 * @return 按 LE 拼出的 32 位值
 * @note 纯计算、非阻塞；调用者保证缓冲区有效。
 */
static uint32_t HostCore_ReadLe32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

/**
 * @brief 把 16 位值按小端写入 2 字节缓冲区。
 * @param p 输出缓冲区（≥2 字节）
 * @param v 待写值
 * @note 纯内存操作、非阻塞。
 */
static void HostCore_WriteLe16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

/**
 * @brief 把 32 位值按小端写入 4 字节缓冲区。
 * @param p 输出缓冲区（≥4 字节）
 * @param v 待写值
 * @note 纯内存操作、非阻塞。
 */
static void HostCore_WriteLe32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

/* 给 PC 回 ACK/NACK */
/**
 * @brief 给 PC 回 ACK/NACK：status(1) + next_seq(2, LE)。
 *
 * @param status    HOST_OK 或 HOST_ERR_*；PC 据此决定继续/重传/放弃
 * @param next_seq  目标已确认到的下一个序号；错误时也带回退基准
 * @note 会阻塞发送一帧（约 23 ms @115200），只能在主循环调用。
 */
static void HostCore_AckUp(uint8_t status, uint16_t next_seq)
{
    HostFrame frame;

    memset(&frame, 0, sizeof(frame));
    frame.cmd = HOST_CMD_ACK;
    /* payload 固定 3 字节：status(1) + next_seq(2, LE) */
    frame.len = 3u;
    frame.payload[0] = status;
    HostCore_WriteLe16(&frame.payload[1], next_seq);
    HostPort_SendUp(&frame);
}

/* 给 RCT6 发一个无参数/小参数命令 */
/**
 * @brief 向 RCT6 发送一个无参数或小参数命令（START/END/PING/ABORT）。
 *
 * @param cmd      HOST_CMD_*（必须是下游可接受的命令）
 * @param payload  参数缓冲区；无参数时可为 NULL
 * @param len      参数字节数，范围 0..HOST_MAX_PAYLOAD
 * @note 会阻塞发送一帧，只能在主循环调用；
 *       不做长度校验，调用者保证 len 不超过 frame.payload 容量。
 */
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

/**
 * @brief 向 RCT6 转发 START，payload=app_len(4, LE)。
 * @note 阻塞发送一帧；调用后进入/保持 WAIT_START_ACK，由主循环超时重发。
 */
static void HostCore_SendStartDown(void)
{
    uint8_t payload[4];

    HostCore_WriteLe32(payload, s_total_len);
    HostCore_SendDownCmd(HOST_CMD_START, payload, 4u);
}

/**
 * @brief 向 RCT6 转发 END，payload=app_crc32(4, LE)。
 * @param crc32 已通过本地校验的整包 CRC32
 * @note 阻塞发送一帧；调用者已在 HandleEnd 里把状态切到 WAIT_END_ACK。
 */
static void HostCore_SendEndDown(uint32_t crc32)
{
    uint8_t payload[4];

    HostCore_WriteLe32(payload, crc32);
    HostCore_SendDownCmd(HOST_CMD_END, payload, 4u);
}

/**
 * @brief 向 RCT6 发 PING（无 payload），用于窗口 ACK 超时后查询期望 seq。
 * @note 阻塞发送一帧；目标回 ACK(status, next_seq) 后由 OnDownFrame 决定重发位置。
 */
static void HostCore_SendPingDown(void)
{
    HostCore_SendDownCmd(HOST_CMD_PING, NULL, 0u);
}

/**
 * @brief 向 RCT6 转发一个 DATA 帧：seq(2, LE) + data。
 * @param chunk 窗口中的一块固件数据
 * @note 阻塞发送一帧（最长 2+256+7=265 B，约 23 ms @115200）。
 */
static void HostCore_SendDataDown(const HostChunk *chunk)
{
    HostFrame frame;

    memset(&frame, 0, sizeof(frame));
    frame.cmd = HOST_CMD_DATA;
    /* len = seq(2) + 固件数据长度 */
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
 *
 * 步骤：
 *   1) 窗口为空直接返回；
 *   2) 按 seq 顺序逐帧调用 HostCore_SendDataDown()；
 *   3) 切到 WAIT_DATA_ACK，记录发送时刻并清零重试计数。
 *
 * @note 循环内每帧都会阻塞发送，整体耗时约 8×23 ms；只能在主循环调用。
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
 * @param seq 目标 ACK 里的 next_seq，表示“这个序号及之后都还没确认”
 * @return 1=重发成功；0=seq 不在当前窗口，无法重发
 *
 * @note 重发后重置重试计数，因为目标已经给出了新的进度；
 *       循环发送会阻塞，只能在主循环调用。
 */
static int HostCore_ResendFrom(uint16_t seq)
{
    uint16_t window_end = (uint16_t)(s_window_start_seq + s_window_count);
    uint16_t index;

    /* next_seq 必须落在 [window_start, window_end) 才有缓存可重发；
     * 小于窗口起点说明目标回退太远，只能报错让 PC 重新对齐。 */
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

/**
 * @brief 清空一次会话的所有进度，准备新的 START 或回到初始状态。
 *
 * @note 只清状态机变量，不动 UART 环形缓冲；CRC32 重置为初值。
 *       不改变 s_state，由调用者决定切到 IDLE/WAIT_START_ACK。
 */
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

/**
 * @brief 处理 PC 的 START：校验长度、必要时回 ACK、转发给 RCT6。
 *
 * 判定顺序（与 PC 重发策略配合）：
 *   1) len 必须为 4，否则回 HOST_ERR_LEN；
 *   2) 若本会话仍在进行且目标已接受过 START，直接回 ACK(OK,0)，
 *      避免重复转发导致 RCT6 重新擦除；
 *   3) 正在等 START ACK 时忽略重复 START；
 *   4) 其他非 IDLE/ERROR/DONE 状态回 HOST_ERR_STATE；
 *   5) 校验 app_len 在 (0, 238 KB] 内；
 *   6) 重置会话 → 记录总长 → 发 START → 等 ACK。
 *
 * @param frame PC 发来的 START 帧（payload=app_len(4, LE)）
 * @note 会阻塞发送下游帧与上游 ACK；只能在主循环调用。
 */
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
    /* 0 长度无意义；超过 238 KB 会写穿 RCT6 的 App 区，必须提前拒绝。 */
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

/**
 * @brief 处理 PC 的 DATA：校验序号/长度，入窗口并增量算 CRC32。
 *
 * 判定顺序：
 *   1) payload 至少 2 字节（seq）；
 *   2) 只有 COLLECT 状态才收 DATA，否则回 NACK(已确认位置)；
 *   3) data_len = len-2，必须在 1..256；
 *   4) seq < 期望值：旧帧重发，只回 ACK(目标已确认位置)，不入窗；
 *   5) seq > 期望值：跳号，回 NACK(期望 seq)；
 *   6) 窗口已满：回 NACK，等窗口转发完；
 *   7) 入窗、更新 CRC/期望 seq/计数和时间戳；
 *   8) 满 8 帧或短帧（最后一帧）立即转发窗口。
 *
 * @param frame PC 发来的 DATA 帧（payload=seq(2, LE)+data）
 * @note 入窗只是内存拷贝；触发 SendWindow 时会阻塞发送 8 帧。
 */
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

    /* 0 字节 DATA 无意义；>256 超出单块缓存，直接拒绝。 */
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

    /* 窗口第一帧决定窗口基准 seq，后续 ACK 的 next_seq 靠它换算下标。 */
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

/**
 * @brief 处理 PC 的 END：本地校验整包 CRC32，通过后转发给 RCT6。
 *
 * 判定顺序：
 *   1) payload 必须为 4 字节 app_crc32；
 *   2) 必须处于 COLLECT；
 *   3) 窗口必须已清空（PC 应先等上一个窗口 ACK）；
 *   4) 本地 CRC32 必须与 PC 一致，否则回 HOST_ERR_VERIFY 并进 ERROR，
 *      不把坏 END 转给 RCT6；
 *   5) 通过则切 WAIT_END_ACK，转发 END。
 *
 * @param frame PC 发来的 END 帧（payload=app_crc32(4, LE)）
 * @note 会阻塞发送上游 ACK/下游 END；只能在主循环调用。
 */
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

/**
 * @brief 处理 PC 的 PING：告诉 PC 目标已经确认到哪个 seq。
 *
 * START 阶段目标还没确认，不能假装成功，回 HOST_ERR_STATE；
 * 其他阶段回 ACK(OK, s_up_acked_seq)，PC 从这里回退。
 *
 * @note 会阻塞发送上游 ACK；只能在主循环调用。
 */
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

/**
 * @brief 上游帧分发：按 cmd 把 PC 命令交给对应处理函数。
 *
 * 命令映射：
 *   START → HandleStart（开始会话）
 *   DATA  → HandleData（入窗口）
 *   END   → HandleEnd（整包校验并收尾）
 *   PING  → HandlePing（查询已确认进度）
 *   ABORT → 透传 ABORT 给 RCT6，回 ACK 并清会话回 IDLE
 *   其他   → 回 HOST_ERR_STATE，不改变状态
 *
 * @param frame 已通过 CRC16 校验的上游帧
 * @note 会触发阻塞发送；只能在主循环调用，不可在 ISR 中调用。
 */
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
        /* ABORT 不区分状态：先通知目标停止，再回 PC，最后清会话。
         * 顺序不能反，否则清会话后就没有上下文可转发。 */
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

/**
 * @brief 下游帧分发：处理 RCT6 的 ACK(status, next_seq)。
 *
 * 只接受 cmd=ACK 且 len>=3 的帧，其他帧静默丢弃。
 * 按当前状态分别处理：
 *   - WAIT_START_ACK：OK/ERR_STATE 都视为 START 成功，进入 COLLECT；
 *   - WAIT_DATA_ACK ：OK 且 next_seq==窗口末尾 → 回 ACK 给 PC；
 *                      next_seq 落在窗口中间 → 从该位置重发；
 *                      其他 → 报错；
 *   - WAIT_END_ACK  ：OK → 回 ACK 给 PC 并进 DONE，否则 ERROR；
 *   - 其他状态      ：忽略（可能是上一次会话的迟到 ACK）。
 *
 * @param frame 下游解析出的帧
 * @note 会触发阻塞发送；只能在主循环调用。
 */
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
            /* 目标只确认到中间：从 next_seq 重发。
             * ResendFrom 失败（序号不在窗口内）时不额外处理，
             * 交给后续 DATA 超时 → PING → 重试耗尽报错。 */
            (void)HostCore_ResendFrom(next_seq);
        }
        else
        {
            /* next_seq 跳出窗口范围：缓存已无法覆盖，只能让 PC 重新对齐 */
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
        /* 迟到/重复的 ACK：当前状态不需要，直接忽略 */
        break;
    }
}

/* ============================ 主循环任务 ============================ */

/**
 * @brief 初始化状态机：清会话、进 IDLE、记录初始时间戳。
 *
 * @note 不初始化 UART（由 HostPort_Init 负责）；主循环前调用一次。
 */
void HostCore_Init(void)
{
    HostCore_ResetSession();
    s_state = HOST_ST_IDLE;
    s_last_up_ms = HostPort_GetTick();
    s_last_down_ms = s_last_up_ms;
}

/**
 * @brief 状态机单步：收帧、窗口转发、超时/重试。
 *
 * 执行顺序（每 1 ms 调用一次）：
 *   1) 排空上游：PC 的帧全部处理完；
 *   2) 排空下游：RCT6 的 ACK 全部处理完；
 *   3) 窗口静默 20 ms：判定 PC 本窗口发完，整窗转发；
 *   4) START 超时：重发 START，重试耗尽报错；
 *   5) DATA 超时：发 PING 查询期望 seq，重试耗尽报错；
 *   6) END 超时：报错（目标可能已跳 App，ACK 丢失）。
 *
 * @note 非阻塞轮询，但内部的发送/处理函数会阻塞单帧时间；
 *       只能在主循环调用，不可在 ISR 中调用。
 */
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
     *    用 20 ms 帧间间隔判断这一窗口已经发完。
     *    只在 COLLECT 且有缓存时触发，避免空窗口反复发送。 */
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
