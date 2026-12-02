/**
 * @file    boot.h
 * @brief   Bootloader 公共定义：Flash 分区、升级协议、CRC、日志接口。
 *
 * 分层关系：
 *
 *   main.c          初始化时钟/日志/传输层，跑主循环
 *        │
 *        ├── port_uart.c / port_can.c   只负责“收一帧/发一帧”
 *        │
 *        └── boot_core.c                升级状态机（与传输方式无关）
 *                 │
 *                 └── boot_flash.c       F103 页擦除/半字编程/Meta
 *
 * 建议阅读顺序：
 *   boot.h -> main.c -> port_uart.c（或 port_can.c）
 *          -> boot_core.c -> boot_flash.c
 *
 * 两个构建目标：
 *   boot_uart：链接 port_uart.c，通过 USART1 升级
 *   boot_can ：链接 port_can.c，通过 CAN1 升级
 *   两者共用 boot_core.c / boot_flash.c / boot_proto.c，
 *   所以 Flash 写入和掉电保护只有一份代码。
 *
 * 逻辑主线：
 *   BootCore_Init() 决定“等升级还是 3 秒后跳 App”
 *   -> BootCore_Task() 非阻塞收帧
 *   -> BootCore_HandleFrame() 按 CMD 分发
 *   -> boot_flash.c 落盘并用 Meta 做掉电保护
 *   -> HandleEnd() 校验通过后写 Meta=VALID 并跳 App。
 */

#ifndef BOOT_H
#define BOOT_H

#include <stdint.h>

/* ============================ Flash 分区 ============================
 * STM32F103RCT6: 256 KB Flash / 48 KB RAM，页大小 2 KB（高密度）。
 *
 *   0x08000000  +----------------------+
 *               | Bootloader  16 KB     |  本工程，两个传输版本共用
 *   0x08004000  +----------------------+
 *               | App         238 KB    |  App 必须链接到这里
 *   0x0803F800  +----------------------+
 *               | Meta        2 KB      |  升级元数据（长度/CRC/状态）
 *   0x08040000  +----------------------+
 */
#define BOOT_FLASH_BASE        0x08000000u
#define BOOT_FLASH_SIZE        (256u * 1024u)
#define BOOT_PAGE_SIZE         2048u
#define BOOT_REGION_SIZE       (16u * 1024u)
#define BOOT_APP_BASE          (BOOT_FLASH_BASE + BOOT_REGION_SIZE)
#define BOOT_META_ADDR         (BOOT_FLASH_BASE + BOOT_FLASH_SIZE - BOOT_PAGE_SIZE)
#define BOOT_APP_MAX_SIZE      (BOOT_META_ADDR - BOOT_APP_BASE)

#define BOOT_RAM_BASE          0x20000000u
#define BOOT_RAM_SIZE          (48u * 1024u)
#define BOOT_RAM_END           (BOOT_RAM_BASE + BOOT_RAM_SIZE)

/* ============================ 运行参数 ============================ */
#define BOOT_WAIT_START_MS     3000u    /* 上电后等待上位机 START 的时间 */
#define BOOT_RX_TIMEOUT_MS     5000u    /* 接收过程中断流超时 */
#define BOOT_UART_BAUD         115200u  /* UART 版：USART1 PA9/PA10 */
#define BOOT_CAN_BITRATE_KBPS  500u     /* CAN 版：CAN1 PA11/PA12，可改 1000 */
#define BOOT_CAN_HOST_ID       0x7E0u   /* PC/USB-CAN -> MCU */
#define BOOT_CAN_DEV_ID        0x7E1u   /* MCU -> PC/USB-CAN */

/* BKP_DR1 的 16 位魔术字：App 写它再复位，Boot 收到后停在升级模式。
 * F103 的 BKP 寄存器只有 16 位，不要用 32 位魔术字。 */
#define BOOT_BKP_MAGIC         0xB007u

/* Meta 页魔术字与版本 */
#define BOOT_META_MAGIC        0x424F4F54u  /* "BOOT" */
#define BOOT_META_VERSION      1u

/* ============================ 升级协议 ============================
 * 帧格式（UART 与 CAN 共用同一套命令语义）：
 *
 *   AA 55 | CMD | LEN_L LEN_H | PAYLOAD ... | CRC16_L CRC16_H
 *
 * CRC16: CCITT-FALSE，poly=0x1021，init=0xFFFF，覆盖 CMD+LEN+PAYLOAD。
 * 整包 CRC32: poly=0xEDB88320，init=0xFFFFFFFF，结果取反。
 *
 * CMD_START : payload = app_len(4, LE)
 * CMD_DATA  : payload = seq(2, LE) + data
 * CMD_END   : payload = app_crc32(4, LE)，收到后做整包 CRC32 校验并写 Meta
 *
 * CAN 一帧 8 字节怎么装下 seq(2)+data：
 *   byte0=CMD, byte1=seq_L, byte2=seq_H, byte3..7=data（5 字节）
 * CMD_ABORT : 放弃本次升级
 * CMD_PING  : 查询当前期望的 seq，用于丢帧后重传
 * CMD_ACK   : payload = status(1) + next_seq(2, LE)
 *
 * 为什么 CRC 放在 END 而不是 START：CAN 一帧只有 8 字节，
 * START 还要放 4 字节长度，塞不下 4 字节 CRC；统一成 START=长度、END=CRC
 * 后，UART 和 CAN 的状态机、上位机代码可以完全共用。
 */
#define BOOT_SOF0              0xAAu
#define BOOT_SOF1              0x55u
#define BOOT_MAX_PAYLOAD       260u
#define BOOT_ACK_EVERY         8u       /* 每 8 帧回一次 ACK；UART 8×256=2048 B，CAN 8×5=40 B */

/**
 * @brief 升级命令字。
 *
 * START : 上位机告诉 Boot “这次 App 有多长”，payload=app_len(4, LE)
 * DATA  : 固件数据，payload=seq(2, LE)+data
 * END   : 传输结束，payload=整包 CRC32(4, LE)
 * ABORT : 放弃本次升级
 * PING  : 丢帧后查询 Boot 当前期望的 seq
 * ACK   : Boot -> 上位机，payload=status(1)+next_seq(2, LE)
 */
typedef enum
{
    BOOT_CMD_START = 0x01,
    BOOT_CMD_DATA  = 0x02,
    BOOT_CMD_END   = 0x03,
    BOOT_CMD_ABORT = 0x04,
    BOOT_CMD_PING  = 0x05,
    BOOT_CMD_ACK   = 0x81
} BootCmd;

/**
 * @brief ACK 里的状态码。
 *
 * Boot 收到错误时不会静默丢弃，而是回一个带 next_seq 的 ACK/NACK，
 * 上位机据此决定“重传 / 放弃 / 重新 START”。
 */
typedef enum
{
    BOOT_OK = 0,          /* 成功 */
    BOOT_ERR_CRC = 1,     /* 帧 CRC16 错（预留给传输层） */
    BOOT_ERR_SEQ = 2,     /* 序号不连续，按 next_seq 重传 */
    BOOT_ERR_FLASH = 3,   /* 擦除/写入/Meta 失败 */
    BOOT_ERR_LEN = 4,     /* 长度非法或超过 App 区 */
    BOOT_ERR_STATE = 5,   /* 当前状态不接受该命令 */
    BOOT_ERR_VERIFY = 6   /* 整包 CRC 或 App 向量校验失败 */
} BootStatus;

/**
 * @brief 传输层交给状态机的一帧。
 *
 * 两个传输层都统一成这个结构：
 *   UART：从 AA55 帧解析出来；
 *   CAN ：把 8 字节 CAN 帧按规则拆装后填进来。
 *
 * 注意 payload 是 260 字节：
 *   UART DATA = seq(2) + 256 数据 = 258；
 *   CAN  DATA = seq(2) + 5 数据 = 7；
 *   260 是留了余量的统一上限。
 */
typedef struct
{
    uint8_t  cmd;                       /* BootCmd */
    uint16_t len;                       /* payload 有效字节数 */
    uint8_t  payload[BOOT_MAX_PAYLOAD]; /* 命令参数/数据 */
} BootFrame;

/* ============================ 工具函数 ============================ */

/**
 * @brief 帧级 CRC16（CCITT-FALSE）。
 * @param data 数据首地址
 * @param len  字节数
 * @retval 16 位 CRC；poly=0x1021，init=0xFFFF，不取反
 * @note 纯 RAM 计算，无阻塞、不访问外设，可在中断上下文调用。
 */
uint16_t BootCrc16(const uint8_t *data, uint32_t len);

/**
 * @brief 取整包 CRC32 的初值。
 * @param 无
 * @retval 0xFFFFFFFF（标准 CRC32 初始中间值）
 * @note 纯常量返回，可在任意上下文调用。
 */
uint32_t BootCrc32Start(void);

/**
 * @brief 增量更新整包 CRC32。
 * @param crc  上一次的中间值（首次传 BootCrc32Start()）
 * @param data 新数据
 * @param len  字节数
 * @retval 更新后的中间值；poly=0xEDB88320
 * @note 纯 RAM 计算，无阻塞；每帧调用一次，避免缓存整个 App。
 */
uint32_t BootCrc32Update(uint32_t crc, const uint8_t *data, uint32_t len);

/**
 * @brief 整包 CRC32 收尾。
 * @param crc 增量计算得到的中间值
 * @retval 按标准取反后的最终 CRC32
 * @note 纯计算，可在任意上下文调用；只允许在 END 校验时调用一次。
 */
uint32_t BootCrc32Finish(uint32_t crc);

/**
 * @brief 把 BootFrame 编码成 UART 字节流。
 *
 * 布局：AA 55 | CMD | LEN(2, LE) | PAYLOAD | CRC16(2, LE)
 * CRC 覆盖 CMD+LEN+PAYLOAD，不覆盖 AA55。
 *
 * @param frame    待编码的帧
 * @param out      输出缓冲区
 * @param out_size 输出缓冲区大小（至少 frame->len + 7）
 * @retval 写入 out 的字节数；0 表示参数错误或 out 不够大
 * @note 纯内存拷贝 + CRC 计算，无阻塞，可在任意上下文调用。
 */
uint16_t BootFrame_Encode(const BootFrame *frame, uint8_t *out, uint16_t out_size);

/* 日志：两个版本都通过 USART1(PA9) 输出，115200 8N1。
 * UART 版与升级数据共用同一个串口；日志是 ASCII，不会和 0xAA55 帧头冲突。 */

/**
 * @brief 初始化日志串口 USART1（PA9/PA10，115200 8N1）。
 * @param 无
 * @retval 无
 * @note 必须在 g_bootPort.Init() 之前调用；内部 HAL_UART_Init 会短暂阻塞，
 *       只能在 main 初始化阶段调用，不能放中断。
 */
void BootLog_Init(void);

/**
 * @brief 输出一个以 '\0' 结尾的字符串。
 * @param s 字符串；NULL 时直接忽略
 * @retval 无
 * @note 底层是阻塞发送（最长 200 ms），只能在主循环/初始化阶段调用。
 */
void BootLog_Str(const char *s);

/**
 * @brief 输出 8 位十六进制（固定 8 个字符，不足补 0）。
 * @param value 待打印的 32 位值（地址/CRC/长度）
 * @retval 无
 * @note 阻塞发送 8 字节，只能在主循环/初始化阶段调用。
 */
void BootLog_Hex(uint32_t value);

/**
 * @brief 输出十进制（无前导零）。
 * @param value 待打印的 32 位值
 * @retval 无
 * @note 阻塞发送，只能在主循环/初始化阶段调用。
 */
void BootLog_Dec(uint32_t value);

/**
 * @brief 输出 CRLF 换行。
 * @param 无
 * @retval 无
 * @note 阻塞发送 2 字节，只能在主循环/初始化阶段调用。
 */
void BootLog_Line(void);

#endif /* BOOT_H */
