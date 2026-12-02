/**
 * @file    host_proto.h
 * @brief   协议工具：CRC16/CRC32、帧编码、逐字节解析状态机。
 *
 * 这些函数不碰 UART 外设，方便在 PC 上做单元测试，
 * 也方便把同一份逻辑复用到别的传输层。
 */

#ifndef HOST_PROTO_H
#define HOST_PROTO_H

#include "host.h"

typedef enum
{
    HOST_PARSE_SOF0 = 0,
    HOST_PARSE_SOF1,
    HOST_PARSE_CMD,
    HOST_PARSE_LEN0,
    HOST_PARSE_LEN1,
    HOST_PARSE_PAYLOAD,
    HOST_PARSE_CRC0,
    HOST_PARSE_CRC1
} HostParseState;

typedef struct
{
    HostParseState state;
    HostFrame      frame;
    uint8_t        body[3u + HOST_MAX_PAYLOAD]; /* CMD + LEN + PAYLOAD，用于连续算 CRC */
    uint16_t       body_pos;
    uint8_t        crc_lo;
} HostParser;

void HostParser_Init(HostParser *parser);

/**
 * @brief 喂一个字节；凑成完整帧且 CRC 正确时返回 1，并把帧写到 out。
 *
 * 返回 0 表示“还没收完 / 这一帧被丢弃”，调用者继续喂下一个字节。
 */
int HostParser_Feed(HostParser *parser, uint8_t byte, HostFrame *out);

uint16_t HostCrc16(const uint8_t *data, uint32_t len);
uint32_t HostCrc32Start(void);
uint32_t HostCrc32Update(uint32_t crc, const uint8_t *data, uint32_t len);
uint32_t HostCrc32Finish(uint32_t crc);

/* 把 HostFrame 编码成 UART 字节流，返回总长度；0 表示失败 */
uint16_t HostFrame_Encode(const HostFrame *frame, uint8_t *out, uint16_t out_size);

#endif /* HOST_PROTO_H */
