/**
 * @file    host.h
 * @brief   C8T6 板卡上位机：协议定义、常量、数据结构。
 *
 * 方案 B2（本文件实现的版本）：
 *   PC ──USART2──> C8T6 ──USART1──> RCT6 Bootloader
 *
 * 为什么 C8T6 只做“带协议的转发”：
 *   C8T6 只有 64 KB Flash、20 KB RAM，装不下 238 KB 的 app.bin。
 *   所以它不存整包镜像，只缓存一个 8 帧窗口（8 × 256 B = 2 KB），
 *   收到 PC 的一个窗口后转发给 RCT6，等 RCT6 回 ACK，再 ACK 给 PC。
 *
 * 协议与 bootloader/Inc/boot.h 完全一致：
 *   AA 55 | CMD | LEN(2, LE) | PAYLOAD | CRC16(2, LE)
 *
 *   START : payload = app_len(4, LE)
 *   DATA  : payload = seq(2, LE) + data(<=256)
 *   END   : payload = app_crc32(4, LE)
 *   ABORT : 无 payload
 *   PING  : 无 payload
 *   ACK   : payload = status(1) + next_seq(2, LE)
 *
 * 注意：
 *   1. 这个工程是“参考实现/可读代码”，不是量产上位机；
 *   2. 它使用 shared/startup_stm32f103xe.s（工程里现成的启动文件），
 *      正式产品建议换成 startup_stm32f103xb.s，并把编译宏改成 STM32F103xB；
 *   3. 上、下游都用 UART 115200 8N1，所以 seq 可以 1:1 转发。
 */

#ifndef HOST_H
#define HOST_H

#include <stdint.h>

/* ============================ 协议常量 ============================ */
#define HOST_SOF0               0xAAu
#define HOST_SOF1               0x55u

#define HOST_CMD_START          0x01u
#define HOST_CMD_DATA           0x02u
#define HOST_CMD_END            0x03u
#define HOST_CMD_ABORT          0x04u
#define HOST_CMD_PING           0x05u
#define HOST_CMD_ACK            0x81u

#define HOST_OK                 0u
#define HOST_ERR_CRC            1u   /* 预留给传输层 */
#define HOST_ERR_SEQ            2u
#define HOST_ERR_FLASH          3u
#define HOST_ERR_LEN            4u
#define HOST_ERR_STATE          5u
#define HOST_ERR_VERIFY         6u

/* ============================ 缓冲与窗口 ============================ */
#define HOST_MAX_PAYLOAD        260u
#define HOST_CHUNK              256u  /* 每个 DATA 帧携带的固件字节数 */
#define HOST_WINDOW             8u    /* 一次转发 8 帧，和 bootloader 的 ACK_EVERY 一致 */
#define HOST_APP_MAX_SIZE       (238u * 1024u) /* 目标板 App 区上限 */

/* 上游 PC 连续发 8 帧后不会立刻“结束窗口”，
 * 用 20 ms 的帧间间隔判断“这一窗口发完了”。
 * 115200 下一帧 265 B 约 23 ms，8 帧约 184 ms；
 * 20 ms 大于一帧的传输时间，又远小于 PC 的 2 s ACK 超时。 */
#define HOST_WINDOW_GAP_MS      20u

/* 超时与重试：和 PC 上位机 iap_host.py 的策略保持一致 */
#define HOST_START_TIMEOUT_MS   1200u
#define HOST_START_RETRY_MAX    3u

/* 下游 DATA 超时必须明显小于 PC 的 2 s 等待：
 *   500 ms 等 ACK + 500 ms 等 PING 的回复 = 1 s，落在 PC 的 2 s 之内。
 * 这样 PC 不会在 C8T6 还在重试时先超时，避免“两端同时回退”的混乱。 */
#define HOST_DATA_TIMEOUT_MS    500u
#define HOST_DATA_RETRY_MAX     1u

#define HOST_END_TIMEOUT_MS     6000u

/* ============================ 数据结构 ============================ */
typedef struct
{
    uint8_t  cmd;                       /* HOST_CMD_* */
    uint16_t len;                       /* payload 有效字节数 */
    uint8_t  payload[HOST_MAX_PAYLOAD]; /* 命令参数/数据 */
} HostFrame;

/* 一个待转发的固件块：seq + 数据。
 * 只缓存一个窗口，所以窗口大小 × 每帧 256 B = 2 KB。 */
typedef struct
{
    uint16_t seq;
    uint16_t len;
    uint8_t  data[HOST_CHUNK];
} HostChunk;

/* ============================ 状态机接口 ============================ */
typedef enum
{
    HOST_ST_IDLE = 0,       /* 等 PC 的 START */
    HOST_ST_WAIT_START_ACK, /* START 已转发给 RCT6，等它 ACK */
    HOST_ST_COLLECT,        /* 正在收 PC 的一个 DATA 窗口 */
    HOST_ST_WAIT_DATA_ACK,  /* 窗口已转发给 RCT6，等它 ACK */
    HOST_ST_WAIT_END_ACK,   /* END 已转发，等最终验收 */
    HOST_ST_DONE,           /* 升级完成 */
    HOST_ST_ERROR           /* 出错，等 PC 重新 START */
} HostState;

void HostCore_Init(void);
void HostCore_Task(void);

/* 传输层把解析好的帧交给状态机（由 port_uart.c 调用） */
void HostCore_OnUpFrame(const HostFrame *frame);
void HostCore_OnDownFrame(const HostFrame *frame);

#endif /* HOST_H */
