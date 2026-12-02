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
 *
 * ---------------------------------------------------------------------------
 * 在本仓库“PC → C8T6 → RCT6”链路上的角色：
 *   PC  ：IAP 上位机（如 iap_host.py），把固件切成 256 B 的 DATA 帧；
 *   C8T6：本工程，只做“协议感知的缓存 + 转发 + 重试”，不保存整包镜像；
 *   RCT6：真正被升级的目标，由 Bootloader 擦写 Flash 并回 ACK。
 *
 * 调用关系（自上而下）：
 *   main.c
 *     ├─ HostPort_Init()   初始化双 UART、NVIC 与中断接收
 *     ├─ HostCore_Init()   清空会话变量，进入 IDLE
 *     └─ while(1) HostCore_Task()
 *          ├─ HostPort_PollUp()   → HostCore_OnUpFrame()   处理 PC 命令
 *          ├─ HostPort_PollDown() → HostCore_OnDownFrame() 处理 RCT6 ACK
 *          └─ 窗口/超时判定 → HostCore_SendWindow() / SendStartDown() / SendPingDown()
 *   port_uart.c 的 UART 中断只把单字节压入环形缓冲；
 *   帧解析（HostParser_Feed）、CRC 校验与转发都在主循环完成。
 *
 * 一次正常升级的关键流程：
 *   1) PC 发 START(app_len) → C8T6 转发 → RCT6 回 ACK(OK, 0)；
 *   2) PC 连续发 DATA(seq, data)，C8T6 缓存满 8 帧或遇到短帧后整窗转发；
 *   3) RCT6 回 ACK(OK, next_seq)，C8T6 再 ACK 给 PC，PC 继续下一窗口；
 *   4) PC 发 END(app_crc32)，C8T6 先本地核对整包 CRC32，再转发给 RCT6；
 *   5) RCT6 验收后回 ACK(OK, ...)，C8T6 回 ACK 给 PC，进入 DONE。
 *
 * 物理层说明：
 *   本工程链路是 UART，没有经典 CAN“一帧只有 8 字节”的限制。
 *   同一套命令语义跑在 CAN 上时（参见 bootloader/Inc/boot.h、
 *   bootloader/Src/port_can.c），8 字节帧的字段映射为：
 *     DATA  ：byte0=CMD、byte1..2=seq(LE)、byte3..7=5 字节固件数据；
 *     START ：byte0=CMD、byte2..5=app_len(LE)；
 *     END   ：byte0=CMD、byte2..5=app_crc32(LE)；
 *     ACK   ：byte0=0x81、byte1=status、byte2..3=next_seq(LE)。
 *   本工程统一用 16 位 seq 和 260 字节 payload，正是为了 UART/CAN 共用状态机。
 */

#ifndef HOST_H
#define HOST_H

#include <stdint.h>

/* ============================ 协议常量 ============================ */
/* 帧头：固定两字节 AA 55，用于逐字节解析时重新同步。
 * 选 AA55 的原因：二进制固件里连续出现 AA 55 的概率低，
 * 且与 ASCII 日志（0x20~0x7E）不会冲突。 */
#define HOST_SOF0               0xAAu
#define HOST_SOF1               0x55u

/* 命令字：与 bootloader/Inc/boot.h 的 BootCmd 必须逐位一致；
 * C8T6 只做转发，不改命令字，所以两端能直接对话。
 *   START 开始升级，payload=app_len(4, LE)
 *   DATA  固件数据，payload=seq(2, LE)+data
 *   END   结束升级，payload=app_crc32(4, LE)
 *   ABORT 放弃本次升级，无 payload
 *   PING  查询目标期望 seq，无 payload
 *   ACK   目标应答，payload=status(1)+next_seq(2, LE)
 * START/DATA/END/ABORT/PING 由 PC 发往 RCT6；
 * ACK 由 RCT6 发往 PC，C8T6 只做中转。 */
#define HOST_CMD_START          0x01u
#define HOST_CMD_DATA           0x02u
#define HOST_CMD_END            0x03u
#define HOST_CMD_ABORT          0x04u
#define HOST_CMD_PING           0x05u
#define HOST_CMD_ACK            0x81u

/* ACK 状态码：数值与 BootStatus 一一对应，PC 据此决定重传/放弃/重来。
 * 这些值会原样出现在 ACK 的 payload[0]。 */
#define HOST_OK                 0u
#define HOST_ERR_CRC            1u   /* 预留给传输层 */
#define HOST_ERR_SEQ            2u
#define HOST_ERR_FLASH          3u
#define HOST_ERR_LEN            4u
#define HOST_ERR_STATE          5u
#define HOST_ERR_VERIFY         6u

/* ============================ 缓冲与窗口 ============================ */
/* 单帧 payload 上限：UART 版 DATA 最大为 seq(2)+256=258，
 * 260 是留了 2 字节余量的统一上限；HostFrame.payload 按此开数组。 */
#define HOST_MAX_PAYLOAD        260u
/* 每个 DATA 帧携带的固件字节数：256 是 2 的幂，便于 PC 切包；
 * 8 帧 × 256 B = 2 KB，正好是一个窗口的缓存量。 */
#define HOST_CHUNK              256u  /* 每个 DATA 帧携带的固件字节数 */
/* 一次转发 8 帧，和 bootloader 的 ACK_EVERY 一致；
 * 目标每收 8 帧回一次 ACK，C8T6 也按 8 帧组织窗口。 */
#define HOST_WINDOW             8u    /* 一次转发 8 帧，和 bootloader 的 ACK_EVERY 一致 */
/* RCT6 App 区上限 = 256 KB - 16 KB(Boot) - 2 KB(Meta) = 238 KB；
 * 与 bootloader/Inc/boot.h 的 BOOT_APP_MAX_SIZE 保持一致。 */
#define HOST_APP_MAX_SIZE       (238u * 1024u) /* 目标板 App 区上限 */

/* 上游 PC 连续发 8 帧后不会立刻“结束窗口”，
 * 用 20 ms 的帧间间隔判断“这一窗口发完了”。
 * 115200 下一帧 265 B 约 23 ms，8 帧约 184 ms；
 * 20 ms 大于一帧的传输时间，又远小于 PC 的 2 s ACK 超时。 */
#define HOST_WINDOW_GAP_MS      20u

/* 超时与重试：和 PC 上位机 iap_host.py 的策略保持一致。
 * START_TIMEOUT=1200 ms：给 RCT6 擦除/初始化留出时间；
 * RETRY_MAX=3：最多再重发 3 次，之后向上游报错。 */
#define HOST_START_TIMEOUT_MS   1200u
#define HOST_START_RETRY_MAX    3u

/* 下游 DATA 超时必须明显小于 PC 的 2 s 等待：
 *   500 ms 等 ACK + 500 ms 等 PING 的回复 = 1 s，落在 PC 的 2 s 之内。
 * 这样 PC 不会在 C8T6 还在重试时先超时，避免“两端同时回退”的混乱。
 * RETRY_MAX=1：只补一次 PING；目标仍不回就上报错误，避免无限等。 */
#define HOST_DATA_TIMEOUT_MS    500u
#define HOST_DATA_RETRY_MAX     1u

/* END 要等 RCT6 写完 Meta 并校验整包 CRC32，耗时明显更长；
 * 6000 ms 覆盖 238 KB 最后一页擦写与校验，同时仍小于 PC 的 END 等待。 */
#define HOST_END_TIMEOUT_MS     6000u

/* ============================ 数据结构 ============================ */
/* 解析后的一帧：cmd 为 HOST_CMD_*，len 只表示 payload 有效字节数，
 * payload 数组按最大上限开，实际只使用前 len 字节。 */
typedef struct
{
    uint8_t  cmd;                       /* HOST_CMD_* */
    uint16_t len;                       /* payload 有效字节数 */
    uint8_t  payload[HOST_MAX_PAYLOAD]; /* 命令参数/数据 */
} HostFrame;

/* 一个待转发的固件块：seq + 数据。
 * 只缓存一个窗口，所以窗口大小 × 每帧 256 B = 2 KB。
 * seq 使用 16 位：238 KB / 256 B ≈ 952 帧，8 位会在 255 处回绕。 */
typedef struct
{
    uint16_t seq;
    uint16_t len;
    uint8_t  data[HOST_CHUNK];
} HostChunk;

/* ============================ 状态机接口 ============================ */
/* 状态迁移都发生在主循环（HostCore_Task 及其调用链），
 * UART 中断不直接改 s_state，因此不需要临界区保护。 */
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

/* 初始化状态机与会话变量；不碰 UART，主循环开始前调用一次。 */
void HostCore_Init(void);
/* 主循环单步：收帧、转发窗口、处理 ACK 与超时；非阻塞。 */
void HostCore_Task(void);

/* 传输层把解析好的帧交给状态机（由 port_uart.c 调用） */
/* 上游帧（PC→C8T6）：只能在主循环上下文调用，不可在 ISR 中调用。 */
void HostCore_OnUpFrame(const HostFrame *frame);
/* 下游帧（RCT6→C8T6）：同样只在主循环上下文调用。 */
void HostCore_OnDownFrame(const HostFrame *frame);

#endif /* HOST_H */
