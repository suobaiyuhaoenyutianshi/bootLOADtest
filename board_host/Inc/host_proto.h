/**
 * @file    host_proto.h
 * @brief   协议工具：CRC16/CRC32、帧编码、逐字节解析状态机。
 *
 * 这些函数不碰 UART 外设，方便在 PC 上做单元测试，
 * 也方便把同一份逻辑复用到别的传输层。
 *
 * 在链路中的位置：
 *   port_uart.c 的环形缓冲 → HostParser_Feed() 逐字节解析 → HostFrame
 *   → host_core.c 状态机；发送方向 HostFrame_Encode() → HAL_UART_Transmit。
 *
 * C8T6 在链路中的角色：
 *   它用本文件保证上、下行帧完全同构：从 PC 收到的帧先用 CRC16 校验，
 *   再原样编码发给 RCT6；不保存整包镜像，但用增量 CRC32 做本地复核。
 *
 * 关键流程：
 *   接收：环形缓冲逐字节喂入 → 状态机拼出 CMD/LEN/PAYLOAD → CRC16 校验；
 *   发送：HostFrame_Encode() 拼 AA55/长度/CRC16 → UART 阻塞发送一帧。
 *
 * 并发约定：
 *   HostParser_Feed() 会做最多 265 字节的 CRC 计算，只在主循环调用；
 *   ISR 里只允许调用 HostRing_Push()（port_uart.c 内部），不要解析帧。
 */

#ifndef HOST_PROTO_H
#define HOST_PROTO_H

#include "host.h"

/* 逐字节解析状态机：每个状态对应帧里的一个字段。
 * 之所以拆成单字节状态，是为了 UART 中断每次只给 1 字节时也能推进，
 * 且不需要额外缓存整帧再扫描。
 * 状态顺序：SOF0 等 0xAA → SOF1 等 0x55 → CMD → LEN0 → LEN1
 *           → PAYLOAD → CRC0 → CRC1。 */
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

/* 解析器上下文：每个 UART 方向各一个实例（见 port_uart.c 的 HostLink）。
 * body 保存 CMD+LEN+PAYLOAD 的连续副本，累加 CRC 时不用回读 frame。
 *   state   当前解析状态
 *   frame   正在组装的帧，校验通过后整体拷给调用者
 *   body    CMD+LEN+PAYLOAD 的连续副本，用于最后一次性算 CRC16
 *   body_pos body 已写入字节数，也用于反推 payload 下标
 *   crc_lo  暂存 CRC 低字节，等高字节到达再比较 */
typedef struct
{
    HostParseState state;
    HostFrame      frame;
    uint8_t        body[3u + HOST_MAX_PAYLOAD]; /* CMD + LEN + PAYLOAD，用于连续算 CRC */
    uint16_t       body_pos;
    uint8_t        crc_lo;
} HostParser;

/* 清零解析器并回到“找 AA55”状态；主循环初始化时调用。
 * @note 不可在解析进行中由 ISR 并发调用。 */
void HostParser_Init(HostParser *parser);

/**
 * @brief 喂一个字节；凑成完整帧且 CRC 正确时返回 1，并把帧写到 out。
 *
 * 返回 0 表示“还没收完 / 这一帧被丢弃”，调用者继续喂下一个字节。
 *
 * @param parser 解析器上下文（每个方向独立）
 * @param byte   刚从环形缓冲取出的 1 字节
 * @param out    输出帧；仅返回 1 时有效
 * @retval 1 收到完整帧且 CRC16 正确；0 未完成或已丢弃
 * @note 非阻塞，但单帧最坏要算 265 字节 CRC；只能在主循环调用。
 */
int HostParser_Feed(HostParser *parser, uint8_t byte, HostFrame *out);

/* CRC16-CCITT-FALSE：poly=0x1021、init=0xFFFF、不取反/不反射。
 * 覆盖 CMD+LEN+PAYLOAD，不覆盖 AA55；结果按小端放帧尾。
 * @param data 待校验缓冲区
 * @param len  字节数
 * @return 16 位 CRC
 * @note 纯计算、非阻塞；可在任意上下文调用（但通常只在主循环）。 */
uint16_t HostCrc16(const uint8_t *data, uint32_t len);

/* 整包 CRC32 增量计算三件套：Start 给初值，Update 可多次调用，
 * Finish 取反得到最终值。C8T6 不存整包，但边转发边算，
 * 在 END 到达时先本地校验，避免把坏镜像转给 RCT6。
 * @note 三个函数都是纯计算、非阻塞，可在主循环调用。 */
/* @brief 返回 CRC32 初值 0xFFFFFFFF。 */
uint32_t HostCrc32Start(void);
/* @brief 增量更新 CRC32（poly=0xEDB88320）。
 * @param crc 上次中间值；首次传 HostCrc32Start() 的返回值
 * @param data 新数据
 * @param len 字节数
 * @return 新的中间值 */
uint32_t HostCrc32Update(uint32_t crc, const uint8_t *data, uint32_t len);
/* @brief CRC32 收尾：按位取反，得到可直接比较的最终值。 */
uint32_t HostCrc32Finish(uint32_t crc);

/* 把 HostFrame 编码成 UART 字节流，返回总长度；0 表示失败 */
/* 布局：AA 55 | CMD | LEN(2, LE) | PAYLOAD | CRC16(2, LE)，总长 = len + 7。
 * @param frame    待编码帧（len 不得超过 HOST_MAX_PAYLOAD）
 * @param out      输出缓冲
 * @param out_size 输出缓冲容量
 * @return 写入字节数；参数非法或缓冲不足返回 0
 * @note 非阻塞、纯内存操作；可在主循环调用。 */
uint16_t HostFrame_Encode(const HostFrame *frame, uint8_t *out, uint16_t out_size);

#endif /* HOST_PROTO_H */
