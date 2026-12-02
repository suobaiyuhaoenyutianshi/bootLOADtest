/**
 * @file    host_proto.c
 * @brief   C8T6 板卡上位机的协议工具实现。
 *
 * 这里的 CRC、帧格式与 bootloader/Src/boot_proto.c 完全一致，
 * 否则 C8T6 转发给 RCT6 的帧会被 Boot 拒绝。
 */

#include "host_proto.h"

#include <string.h>

/**
 * @brief CRC16-CCITT-FALSE。
 *
 * poly=0x1021, init=0xFFFF, 不取反、不反射。
 * 覆盖 CMD + LEN + PAYLOAD，不覆盖 AA55。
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

/** @brief 标准 CRC32 初值。 */
uint32_t HostCrc32Start(void)
{
    return 0xFFFFFFFFu;
}

/**
 * @brief 增量 CRC32。
 *
 * C8T6 不存整包，但可以边转发边算，
 * 这样 END 到达时能先自己核对一遍 CRC32，再决定要不要转发给 RCT6。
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

/** @brief 标准 CRC32 收尾：按位取反。 */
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
        uint16_t crc = HostCrc16(&out[2], (uint32_t)frame->len + 3u);
        out[5u + frame->len] = (uint8_t)(crc & 0xFFu);
        out[6u + frame->len] = (uint8_t)((crc >> 8) & 0xFFu);
    }

    return total;
}

/** @brief 复位解析状态机，重新找 AA55。 */
static void HostParser_Reset(HostParser *parser)
{
    parser->state = HOST_PARSE_SOF0;
    parser->body_pos = 0u;
}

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
