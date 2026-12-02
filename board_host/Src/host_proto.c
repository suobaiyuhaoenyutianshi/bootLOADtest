/**
 * @file    host_proto.c
 * @brief   C8T6 板卡上位机的协议工具实现。
 *
 * 这里的 CRC、帧格式与 bootloader/Src/boot_proto.c 完全一致，
 * 否则 C8T6 转发给 RCT6 的帧会被 Boot 拒绝。
 *
 * 在链路中的位置：
 *   PC → USART2 → port_uart.c 环形缓冲 → HostParser_Feed() → HostFrame
 *   → host_core.c；发送方向 HostFrame_Encode() → USART1 → RCT6。
 *   本文件不访问任何外设，可在 PC 上单独做单元测试。
 *
 * 帧格式（与 boot.h 相同）：
 *   AA 55 | CMD | LEN_L LEN_H | PAYLOAD | CRC_L CRC_H
 *   CRC16 覆盖 CMD+LEN+PAYLOAD，不覆盖 AA55；所有多字节字段小端。
 *
 * 并发说明：
 *   HostParser_Feed()/HostFrame_Encode() 都可能做较长的 CRC 计算，
 *   只在主循环调用；UART 中断不进入本文件。
 */

#include "host_proto.h"

#include <string.h>

/**
 * @brief CRC16-CCITT-FALSE。
 *
 * poly=0x1021, init=0xFFFF, 不取反、不反射。
 * 覆盖 CMD + LEN + PAYLOAD，不覆盖 AA55。
 *
 * @param data 待校验数据（从 CMD 开始）
 * @param len  字节数
 * @return 16 位 CRC，按小端放到帧尾
 * @note 纯计算、非阻塞；可在主循环调用（不要在 ISR 中对整帧调用）。
 */
uint16_t HostCrc16(const uint8_t *data, uint32_t len)
{
    uint16_t crc = 0xFFFFu;

    for (uint32_t i = 0; i < len; i++)
    {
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

/** @brief 标准 CRC32 初值。
 *  @return 0xFFFFFFFF（与 zlib/Ethernet CRC32 一致）
 *  @note 纯计算、非阻塞。 */
uint32_t HostCrc32Start(void)
{
    return 0xFFFFFFFFu;
}

/**
 * @brief 增量 CRC32。
 *
 * C8T6 不存整包，但可以边转发边算，
 * 这样 END 到达时能先自己核对一遍 CRC32，再决定要不要转发给 RCT6。
 *
 * @param crc  上一次的中间值（首次传 HostCrc32Start()）
 * @param data 新增数据
 * @param len  字节数
 * @return 更新后的中间值；多次调用等价于一次性算完整包
 * @note 纯计算、非阻塞；poly=0xEDB88320（反射多项式）。
 */
uint32_t HostCrc32Update(uint32_t crc, const uint8_t *data, uint32_t len)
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

/** @brief 标准 CRC32 收尾：按位取反。
 *  @param crc HostCrc32Update 返回的中间值
 *  @return 最终 CRC32，可直接与 END 帧里的 app_crc32 比较
 *  @note 纯计算、非阻塞。 */
uint32_t HostCrc32Finish(uint32_t crc)
{
    return crc ^ 0xFFFFFFFFu;
}

/**
 * @brief 把 HostFrame 编码成 UART 线上字节流。
 *
 * 布局：
 *   AA 55 | CMD | LEN_L LEN_H | PAYLOAD | CRC_L CRC_H
 * 总长度 = payload + 7。
 *
 * 字段偏移：
 *   [0..1]=帧头、[2]=CMD、[3..4]=LEN(LE)、[5..]=PAYLOAD、
 *   [5+len..6+len]=CRC16(LE)。
 *
 * @param frame    待编码帧
 * @param out      输出缓冲区
 * @param out_size 输出缓冲区容量
 * @return 总字节数；参数非法、len 超上限或缓冲不足返回 0
 * @note 纯内存操作、非阻塞；单帧最大 267 字节。
 */
uint16_t HostFrame_Encode(const HostFrame *frame, uint8_t *out, uint16_t out_size)
{
    uint16_t total;

    if ((frame == NULL) || (out == NULL) || (frame->len > HOST_MAX_PAYLOAD))
    {
        return 0u;
    }

    total = (uint16_t)(frame->len + 7u);
    if (out_size < total)
    {
        return 0u;
    }

    out[0] = HOST_SOF0;
    out[1] = HOST_SOF1;
    out[2] = frame->cmd;
    out[3] = (uint8_t)(frame->len & 0xFFu);
    out[4] = (uint8_t)((frame->len >> 8) & 0xFFu);
    if (frame->len > 0u)
    {
        memcpy(&out[5], frame->payload, frame->len);
    }

    {
        /* CRC 从 out[2] 开始，覆盖 CMD+LEN+PAYLOAD，共 len+3 字节 */
        uint16_t crc = HostCrc16(&out[2], (uint32_t)frame->len + 3u);
        out[5u + frame->len] = (uint8_t)(crc & 0xFFu);
        out[6u + frame->len] = (uint8_t)((crc >> 8) & 0xFFu);
    }

    return total;
}

/**
 * @brief 复位解析状态机，重新找 AA55。
 * @param parser 解析器上下文
 * @note 只清状态与 body 写位置，不清 frame 内容；供内部丢弃坏帧时调用。
 */
static void HostParser_Reset(HostParser *parser)
{
    parser->state = HOST_PARSE_SOF0;
    parser->body_pos = 0u;
}

/**
 * @brief 初始化解析器：清零后进入“找 AA55”状态。
 * @param parser 解析器上下文；NULL 时安全返回
 * @note 非阻塞；主循环初始化时调用。
 */
void HostParser_Init(HostParser *parser)
{
    if (parser != NULL)
    {
        memset(parser, 0, sizeof(*parser));
        HostParser_Reset(parser);
    }
}

/**
 * @brief 逐字节解析状态机。
 *
 * 为什么不在中断里调用：
 *   解析一帧最多 265 字节，还要算 CRC；放在主循环里，
 *   中断只负责把字节塞进环形缓冲，才不会丢下一字节。
 *
 * 状态推进：
 *   SOF0 → 收到 0xAA → SOF1 → 收到 0x55 → CMD；
 *   CMD/LEN0/LEN1 依次填 frame.cmd、frame.len（小端）；
 *   LEN1 时若 len>260 立即丢弃（防越界），len=0 直接跳到 CRC0；
 *   PAYLOAD 同时写 frame.payload 与 body，供最后连续算 CRC；
 *   CRC0 暂存低字节，CRC1 比较高字节与本地 CRC16；
 *   校验失败只丢当前帧并复位，发送方超时会重传。
 *
 * @param parser 解析器上下文（每个 UART 方向独立）
 * @param byte   下一个字节
 * @param out    输出帧；仅返回 1 时有效
 * @retval 1 完整帧且 CRC 正确；0 未完成或被丢弃
 * @note 非阻塞但可能做 265 字节 CRC；只能在主循环调用。
 */
int HostParser_Feed(HostParser *parser, uint8_t byte, HostFrame *out)
{
    if ((parser == NULL) || (out == NULL))
    {
        return 0;
    }

    switch (parser->state)
    {
    case HOST_PARSE_SOF0:
        if (byte == HOST_SOF0)
        {
            parser->state = HOST_PARSE_SOF1;
        }
        break;

    case HOST_PARSE_SOF1:
        if (byte == HOST_SOF1)
        {
            parser->state = HOST_PARSE_CMD;
        }
        else if (byte != HOST_SOF0)
        {
            /* 允许 AA AA 55 这种重叠帧头 */
            parser->state = HOST_PARSE_SOF0;
        }
        break;

    case HOST_PARSE_CMD:
        parser->frame.cmd = byte;
        parser->body[0] = byte;
        parser->body_pos = 1u;
        parser->state = HOST_PARSE_LEN0;
        break;

    case HOST_PARSE_LEN0:
        parser->frame.len = byte;
        parser->body[1] = byte;
        parser->body_pos = 2u;
        parser->state = HOST_PARSE_LEN1;
        break;

    case HOST_PARSE_LEN1:
        parser->frame.len |= (uint16_t)((uint16_t)byte << 8);
        parser->body[2] = byte;
        parser->body_pos = 3u;
        if (parser->frame.len > HOST_MAX_PAYLOAD)
        {
            HostParser_Reset(parser); /* 长度非法，丢弃，防越界 */
        }
        else if (parser->frame.len == 0u)
        {
            parser->state = HOST_PARSE_CRC0;
        }
        else
        {
            parser->state = HOST_PARSE_PAYLOAD;
        }
        break;

    case HOST_PARSE_PAYLOAD:
        /* body_pos 从 3 开始，所以 payload 下标是 body_pos-3；
         * 同一个字节既写 frame.payload 又写 body，避免事后重拼。 */
        parser->frame.payload[parser->body_pos - 3u] = byte;
        parser->body[parser->body_pos] = byte;
        parser->body_pos++;
        if ((uint16_t)(parser->body_pos - 3u) >= parser->frame.len)
        {
            parser->state = HOST_PARSE_CRC0;
        }
        break;

    case HOST_PARSE_CRC0:
        parser->crc_lo = byte;
        parser->state = HOST_PARSE_CRC1;
        break;

    case HOST_PARSE_CRC1:
    {
        uint16_t crc_rx = (uint16_t)((uint16_t)parser->crc_lo |
                                     ((uint16_t)byte << 8));
        uint16_t crc_calc = HostCrc16(parser->body,
                                      (uint32_t)parser->frame.len + 3u);

        HostParser_Reset(parser);
        if (crc_rx == crc_calc)
        {
            *out = parser->frame;
            return 1;
        }
        /* CRC 错：丢帧，重新找 AA55；发送方超时后会重传 */
        break;
    }

    default:
        HostParser_Reset(parser);
        break;
    }

    return 0;
}
