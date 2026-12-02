/**
 * @file    boot_core.c
 * @brief   升级状态机：收帧、校验、按页写 Flash、写 Meta、跳 App。
 *
 * 这是 Bootloader 的“大脑”，和 UART/CAN 无关：
 *   传输层只把收到的数据变成 BootFrame，本文件只处理帧的含义。
 *
 * 逻辑主线：
 *   BootCore_Task() 取帧 -> BootCore_HandleFrame() 按 CMD 分发
 *   -> Handle{Start,Data,End,Abort}() -> BootFlash_*() 落盘/Meta
 *   -> HandleEnd() 校验通过 -> BootJump_ToApp()。
 *
 * 状态机：
 *
 *   WAIT --START--> RECV --DATA...--> END --CRC/向量 OK--> DONE --> 跳 App
 *     |               |
 *     |               +--接收断流 5 s / ABORT / Flash 错误--> WAIT
 *     |
 *     +--3 s 内没有 START，且 App/Meta 合法--> 跳 App
 *
 * 关键设计（也是和“裸流升级”最大的区别）：
 *
 * 1. START 只记长度，不立刻擦除/作废 Meta。
 *    只有第一帧 DATA 真正要写 Flash 前才把 Meta 标成 UPDATING。
 *    这样“发了 START 又反悔/掉电”不会把旧 App 弄坏。
 *
 * 2. 页缓冲 + 懒擦除。
 *    收到数据先填 2 KB 页缓冲，填满才擦一页、写一页。
 *    避免每收 1 字节就擦一次 Flash（擦一页要 20~40 ms）。
 *
 * 3. ACK 按“已收到的帧数”计数，不按绝对 seq 取模。
 *    丢帧后上位机会 PING，Boot 回 next_seq，上位机从那里重传；
 *    如果按 seq%8 算 ACK，重传窗口会错位，所以用 s_since_ack 计数。
 *
 * 4. 两层校验 + 向量检查。
 *    每帧 CRC16 -> 整包 CRC32 -> App 栈顶/复位向量合法 -> 才写 VALID。
 *
 * 5. 跳转前做完整“交接”。
 *    关中断、清 NVIC、停 SysTick、HAL_DeInit、设 VTOR、设 MSP、DSB/ISB。
 */

#include "boot_core.h"

#include <string.h>
#include "stm32f1xx_hal.h"

typedef enum
{
    BOOT_ST_WAIT = 0,  /* 等 START，或等 3 s 超时跳 App */
    BOOT_ST_RECV,      /* 正在接收 DATA */
    BOOT_ST_DONE       /* 升级完成，准备跳 App */
} BootState;

/* 可见性说明：
 * 本文件的状态变量（s_state、s_meta*、s_can_jump、s_force_wait、s_meta_dirty、
 * s_since_ack、s_expected_len、s_page_buf…）只在主循环上下文读写；
 * UART/CAN 的中断回调只操作传输层的环形缓冲，不会访问这些变量，
 * 因此这里不使用 volatile，编译器的缓存/重排不会造成跨上下文可见性问题。
 * （真正需要 volatile 的是 port_uart.c / port_can.c 里的环形缓冲 head/tail。） */

/* Meta 缓存：BootCore_Init() 启动时从 Flash 读一次，之后只在 RAM 里参与
 * “能不能跳 App”的决策。升级过程中写 Meta 由 BootFlash_WriteMeta() 直接写
 * Flash，不会回写这个缓存。 */
static BootMeta s_meta;

/* 当前状态机状态：WAIT / RECV / DONE。
 * 所有命令处理函数第一件事几乎都是检查它，决定“收不收这条命令”。
 * 只在主循环（HandleStart/HandleData/HandleEnd/BootCore_Task）里改写，
 * 中断不访问，不需要 volatile。 */
static BootState s_state;

/* Meta 读取结果（BootFlash_ReadMeta 的返回值）：
 *   s_meta_state = 0：Meta 合法，内容已经放进 s_meta；
 *   s_meta_state = 1：Meta 页空白（从没走过升级流程）；
 *   s_meta_state = 2：Meta 损坏（magic/version/check 不对）。
 * s_meta_blank 是兼容旧逻辑的布尔形式：1=空白，0=非空白。
 * 这两个字段只在 BootCore_Init() 里写入一次，之后全程只读；
 * 中断不访问，因此不需要 volatile。 */
static uint8_t  s_meta_blank;   /* 1=Meta 页空白 */
static uint8_t  s_meta_state;   /* 0=合法 1=空白 2=损坏 */

/* s_can_jump：本次上电是否允许“3 秒内没 START 就跳 App”。
 *   Init 里算好；一旦本次升级真正写过 App 数据，会在 HandleData 里清 0，
 *   防止升级失败回到 WAIT 后跳进半截 App。
 * s_force_wait：App 通过 BKP_DR1=0xB007 请求升级，强制停在 Boot。
 *   1=本次上电不自动跳 App，必须等上位机发固件。
 *   只在 BootCore_Init() 里按 BKP 置 1，运行期不会清零（要等下次上电重算）。
 * 两个标志都只在主循环读写，中断不访问。 */
static uint8_t  s_can_jump;     /* 1=允许 3 秒后自动跳 App */
static uint8_t  s_force_wait;   /* 1=App 请求升级，禁止自动跳 */

/* s_boot_ms：进入 WAIT 的时刻，用于计算 3 秒等待窗口。
 * s_last_rx_ms：最后一次收到帧的时刻，用于检测 5 秒接收断流。
 * 前者由 Init/Abort/接收超时路径写入；后者在 BootCore_Task 收到任意帧时刷新。 */
static uint32_t s_boot_ms;      /* 3 秒等待窗口的起点 */
static uint32_t s_last_rx_ms;   /* 5 秒断流检测的起点 */

/* 本次升级的进度，全部只在 RAM 里：
 *   START 写 s_expected_len；END 写 s_want_crc；
 *   HandleData 推进 s_received/s_crc/s_next_seq；
 *   START/ABORT/超时由 BootCore_ResetRx 清零。 */
static uint32_t s_expected_len;  /* START 里的 App 总长度（字节） */
static uint32_t s_want_crc;      /* END 里的整包 CRC32，END 之前无意义 */
static uint32_t s_received;      /* 已经收下并计入 CRC 的字节数 */
static uint32_t s_crc;           /* 增量 CRC32 中间值，每帧 DATA 更新一次 */
static uint16_t s_next_seq;      /* 期望的下一帧序号，16 位自然回绕 */

/* 2 KB 页缓冲：
 *   - 静态分配，不占栈；
 *   - 填满一页才擦/写，减少 Flash 擦除次数；
 *   - 页尾不足 2 KB 时补 0xFF，保证整页写满。 */
static uint32_t s_page_addr;                    /* 当前页的 Flash 首地址 */
static uint8_t  s_page_buf[BOOT_PAGE_SIZE];     /* 当前页的 2 KB 暂存区 */

/* s_meta_dirty：本次升级是否已经作废过 Meta。
 *   0=还没动过 App 区；1=已经写过 Meta=UPDATING。
 *   由 HandleData 首次要写 App 前置 1，BootCore_ResetRx() 在 START/ABORT/
 *   超时时清零；作用是让 Meta 页只擦一次，而不是每帧 DATA 都擦。
 * s_since_ack：距离上次 ACK 又收了几帧，用于实现“每 8 帧回一次 ACK”。
 *   HandleData 每收一帧 +1，BootCore_SendAck() 和 ResetRx() 清零。
 * 两者都只在主循环读写，中断不访问。 */
static uint8_t  s_meta_dirty;   /* 0=Meta 还没作废 1=已作废 */
static uint8_t  s_since_ack;    /* 距上次 ACK 的帧数 */

/**
 * @brief 从字节流读小端 32 位。
 *
 * 协议里的 app_len / app_crc 都是小端。这里按字节拼，
 * 不依赖编译器对齐，也不会因为结构体填充而出错。
 *
 * @param p 指向 4 字节小端数据的指针（调用者保证长度足够）
 * @retval 拼好的 32 位值
 * @note 纯内存读取，无阻塞，任意上下文可调用。
 */
static uint32_t BootCore_ReadLe32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

/**
 * @brief 发送 ACK/NACK。
 *
 * ACK payload 固定 3 字节：status(1) + next_seq(2, LE)。
 * 每次发 ACK 都把 s_since_ack 清零，保证重传后“每 8 帧 ACK”
 * 的窗口从 next_seq 重新开始，不会错位。
 *
 * @param status   BOOT_OK 表示成功；其他值表示具体错误
 * @param next_seq 期望的下一帧序号，上位机据此回退重传
 * @retval 无
 * @note 是否阻塞取决于传输层：UART 版 HAL_UART_Transmit 最长 1000 ms，
 *       CAN 版最多等 10 ms 空邮箱；只能在主循环调用，不能在中断里调用。
 */
static void BootCore_SendAck(uint8_t status, uint16_t next_seq)
{
    BootFrame frame;   /* 临时帧：只用来装这一条 ACK/NACK */

    /* 每次发 ACK 都从 0 重新计数：
     * 上位机收到 ACK 后会从 next_seq 重新发一个 8 帧窗口。
     * 这样即使中间丢帧、PING 回退，ACK 窗口也不会错位。 */
    s_since_ack = 0u;

    /* 先清零，保证 payload 里没被用到的字节不是栈上随机值 */
    memset(&frame, 0, sizeof(frame));
    frame.cmd = BOOT_CMD_ACK;   /* 0x81：Boot -> 上位机 */
    frame.len = 3u;             /* ACK 固定 3 字节 */
    frame.payload[0] = status;  /* 0=BOOT_OK，其他=具体错误码 */
    frame.payload[1] = (uint8_t)(next_seq & 0xFFu);         /* next_seq 低字节 */
    frame.payload[2] = (uint8_t)((next_seq >> 8) & 0xFFu);  /* next_seq 高字节 */

    /* 交给传输层：UART 版编码成 AA55 帧发送，CAN 版拆成 8 字节帧发送。
     * 本函数不关心底层是哪种总线。 */
    g_bootPort.Send(&frame);
}

/**
 * @brief 重置一次接收的全部 RAM 状态。
 *
 * 只清长度/CRC/序号/页缓冲/Meta 脏标志，不碰 Flash。
 * START、ABORT、接收超时都会调用它。
 *
 * @param 无
 * @retval 无
 * @note 纯 RAM 操作，无阻塞；只在主循环上下文调用。
 */
static void BootCore_ResetRx(void)
{
    s_expected_len = 0u;            /* 还没有 START，总长度未知 */
    s_want_crc = 0u;                /* END 还没到，期望 CRC 未知 */
    s_received = 0u;                /* 已收字节数归零 */
    s_crc = BootCrc32Start();       /* CRC32 回到标准初值 0xFFFFFFFF */
    s_next_seq = 0u;                /* 新传输从 DATA seq=0 开始 */
    s_page_addr = BOOT_APP_BASE;    /* 页缓冲重新指向 App 区首页 */
    s_meta_dirty = 0u;              /* 新传输还没作废 Meta */
    s_since_ack = 0u;               /* ACK 窗口重新计数 */

    /* 页缓冲恢复成擦除态 0xFF，避免上一轮的尾巴混进新页 */
    memset(s_page_buf, 0xFF, sizeof(s_page_buf));
}

/**
 * @brief 写入最后一页不足 2 KB 的尾部数据。
 *
 * END 时调用。如果 s_received 刚好是 2 KB 的整数倍，
 * 说明最后一页已经在校验前写过了，这里直接返回 0。
 *
 * 不足的部分在 s_page_buf 里保持 0xFF，
 * 所以写进 Flash 的尾部也是擦除态，不会带旧数据。
 *
 * 注意：“只写有效部分”指的是编程长度，不是只擦一部分页。
 * F103 的擦除粒度固定为 2 KB 整页；BootFlash_WritePage() 仍会先擦整页，
 * 然后只对前 offset 字节做半字编程，页内剩余字节不编程、保持 0xFF。
 * 尾部本来就是 0xFF，少编程这些字节只是为了省时间，最终内容完全一样。
 *
 * @param 无（使用 s_received / s_page_addr / s_page_buf）
 * @retval 0=成功或本来就不需要写；-1=擦除/写入失败
 * @note 可能擦写 Flash，耗时 20~40 ms，只能在主循环调用，不能进中断。
 */
static int BootCore_FlushPartialPage(void)
{
    /* 最后一页已经填了多少字节；0 表示刚好整页，不需要再写 */
    uint32_t offset = s_received % BOOT_PAGE_SIZE;

    if (offset == 0u)
    {
        /* 整页在 HandleData 填满时已经擦写过，重复写只会浪费擦除寿命 */
        return 0;
    }

    /* 只编程前 offset 字节；页内剩余部分不编程，保持擦除态 0xFF。
     * 返回值：0=成功，-1=擦除/写入失败。 */
    return BootFlash_WritePage(s_page_addr, s_page_buf, (uint16_t)offset);
}

/**
 * @brief 处理 START：记录 App 总长度，进入接收状态。
 *
 * 这里故意不擦 Flash、也不作废 Meta：
 *   - START 可能是误发；
 *   - 真正开始写第一帧 DATA 之前掉电，旧 App 仍然完整，可以继续跳旧 App。
 * 等 HandleData 第一次要写 Flash 时，才调用 InvalidateMeta。
 *
 * @param frame 收到的 START 帧（payload 前 4 字节为 app_len）
 * @retval 无
 * @note 会调用 SendAck（可能阻塞发送）并修改状态机；只在主循环调用。
 */
static void BootCore_HandleStart(const BootFrame *frame)
{
    uint32_t app_len;   /* 上位机声明的 App 总长度（字节） */

    /* 检查顺序：帧长(只读 RAM) -> 状态机 -> 长度值。
     * 越靠前的检查越便宜；前两项失败时连 payload 都不用解析。 */
    /* START 的 payload 固定 4 字节：只放 app_len。
     * 整包 CRC 放在 END，原因是 CAN 一帧 8 字节装不下“长度+CRC”。 */
    if (frame->len != 4u)
    {
        BootCore_SendAck(BOOT_ERR_LEN, s_next_seq);   /* NACK：START 帧长非法 */
        return;
    }
    /* 已经在接收中又收到 START：说明上位机想重启一次升级。
     * 这里直接拒绝，要求先 ABORT/等超时，避免把已写一半的页缓冲搞乱。 */
    if (s_state == BOOT_ST_RECV)
    {
        BootCore_SendAck(BOOT_ERR_STATE, s_next_seq); /* NACK：当前状态不接受 START */
        return;
    }

    /* 长度必须落在 App 区：0 或超过 238 KB 都直接拒绝，
     * 防止上位机发错文件把擦写范围带出 App 区。 */
    app_len = BootCore_ReadLe32(&frame->payload[0]);  /* 小端读出 4 字节长度 */
    if ((app_len == 0u) || (app_len > BOOT_APP_MAX_SIZE))
    {
        BootCore_SendAck(BOOT_ERR_LEN, s_next_seq);   /* NACK：长度越界 */
        return;
    }

    BootCore_ResetRx();                /* 清掉上一轮残留的 seq/CRC/页缓冲 */
    s_expected_len = app_len;          /* 记住本次要收多少字节 */
    s_state = BOOT_ST_RECV;            /* 进入接收态：之后只收 DATA/END/ABORT */
    s_last_rx_ms = HAL_GetTick();      /* 启动 5 秒断流计时 */

    BootLog_Str("START len=");
    BootLog_Dec(app_len);
    BootLog_Line();

    /* START 成功：next_seq 从 0 开始，上位机接下来发 DATA seq=0 */
    BootCore_SendAck(BOOT_OK, 0u);
}

/**
 * @brief 处理 DATA：序号检查 -> 更新 CRC -> 填页缓冲 -> 满页擦写 -> ACK。
 *
 * 三种序号情况：
 *   seq <  s_next_seq：上位机没收到 ACK，重发了旧帧；只回 ACK，不重复写 Flash；
 *   seq == s_next_seq：正常新帧，写入；
 *   seq >  s_next_seq：中间丢帧；回 NACK(s_next_seq)，让上位机回退重传。
 *
 * 数据先写进 2 KB 页缓冲，只有填满一页才真正擦/写 Flash。
 * 这样既减少擦除次数，也避免“收到半个字节就擦一页”的浪费。
 *
 * @param frame 收到的 DATA 帧（payload = seq(2, LE) + data）
 * @retval 无
 * @note 填满一页时会擦写 Flash（20~40 ms），并调用 SendAck 阻塞发送；
 *       只能在主循环调用，绝不能在中断里调用。
 */
static void BootCore_HandleData(const BootFrame *frame)
{
    uint16_t seq;          /* 本帧的 16 位序号 */
    const uint8_t *data;   /* 指向固件数据（payload 跳过 2 字节 seq 之后） */
    uint32_t data_len;     /* 本帧有效数据长度 */
    uint32_t copied = 0u;  /* 本帧已经拷进页缓冲的字节数 */

    /* 检查顺序：状态 -> 最小帧长 -> 解析 seq -> 三种 seq 分支 -> 越界。
     * 前三项只读 RAM，失败时不会碰 Flash；越界检查放在写页缓冲之前，
     * 保证任何一帧都不会把数据写过 START 声明的 App 尾部。 */
    /* DATA 只能出现在 START 之后；WAIT/DONE 状态下收到都算命令乱序 */
    if (s_state != BOOT_ST_RECV)
    {
        BootCore_SendAck(BOOT_ERR_STATE, s_next_seq);
        return;
    }
    /* DATA 至少要有 2 字节序号；纯空帧没有意义 */
    if (frame->len < 2u)
    {
        BootCore_SendAck(BOOT_ERR_LEN, s_next_seq);
        return;
    }

    /* 序号和数据长度都按小端解析 */
    seq = (uint16_t)((uint16_t)frame->payload[0] | ((uint16_t)frame->payload[1] << 8));
    data = &frame->payload[2];
    data_len = (uint32_t)frame->len - 2u;   /* payload 去掉 seq 后才是固件数据 */

    /* seq < s_next_seq：上位机没收到 ACK，重发了已经处理过的旧帧。
     * 只回 ACK 告诉它当前进度，绝不重复写 Flash。 */
    if (seq < s_next_seq)
    {
        BootCore_SendAck(BOOT_OK, s_next_seq);
        return;
    }
    /* seq > s_next_seq：中间有帧丢了。回 NACK 并带上 s_next_seq，
     * 让上位机从缺的那一帧开始重传。 */
    if (seq != s_next_seq)
    {
        BootCore_SendAck(BOOT_ERR_SEQ, s_next_seq);
        return;
    }
    /* 不允许写超过 START 里声明的长度，否则可能覆盖 App 尾部/Meta */
    if ((s_received + data_len) > s_expected_len)
    {
        BootCore_SendAck(BOOT_ERR_LEN, s_next_seq);   /* NACK：会写超 App 区 */
        return;
    }

    /* 第一帧真正要写 Flash 前才作废 Meta：
     * START 后直接掉电/ABORT，旧 App 仍然完整，可以继续跳；一旦开始写 App，
     * Meta 立即变 UPDATING，掉电后绝不会跳半截程序。 */
    if (s_meta_dirty == 0u)
    {
        if (BootFlash_InvalidateMeta() != 0)
        {
            /* Meta 都写不进去，说明 Flash 已不可信：停止接收，回 WAIT。
             * 此时还没写过 App 数据，旧 App 完整，所以不清 s_can_jump 也安全。 */
            s_state = BOOT_ST_WAIT;
            BootCore_SendAck(BOOT_ERR_FLASH, s_next_seq);
            return;
        }
        /* 本次升级只作废一次 Meta；后面每帧 DATA 不再重复擦写 Meta 页。
         * Meta 页擦除要 20~40 ms，不能每收一帧就做一次。 */
        s_meta_dirty = 1u;
        /* 双重保险：Meta=UPDATING 保护“下次上电”，s_can_jump=0 保护“本次上电”。
         * BootCore_Task 的 3 秒自动跳转只读 s_can_jump、不会重新读 Meta；
         * 此时 App 区已经开始被覆盖，若不清零，END/CRC/断流失败回到 WAIT 后
         * 可能立刻跳进新旧代码混合的 App 区。 */
        s_can_jump = 0u;
    }

    /* CRC32 只覆盖 data 区（不含 seq），和上位机对文件算的 CRC 一致；
     * 页尾补的 0xFF 不参与 CRC。 */
    s_crc = BootCrc32Update(s_crc, data, data_len);

    /* 把这一帧数据按 2 KB 页切分：
     *   page_off=0 时说明进入新页，记下页首地址并把缓冲区填 0xFF；
     *   take 是本轮能写进当前页的字节数；
     *   一页填满就立刻擦/写，避免占用更多 RAM。
     * data_len 可能为 0（只有序号的空 DATA），此时循环不执行，只推进序号。 */
    while (copied < data_len)
    {
        /* 当前页已经填到的偏移；0 表示正好从新页开始 */
        uint32_t page_off = s_received % BOOT_PAGE_SIZE;
        uint32_t space;   /* 当前页还能放多少字节 */
        uint32_t take;    /* 这一轮实际拷多少字节 */

        if (page_off == 0u)
        {
            /* 进入新页：记下它的 Flash 首地址，缓冲恢复成 0xFF */
            s_page_addr = BOOT_APP_BASE + s_received;
            memset(s_page_buf, 0xFF, sizeof(s_page_buf));
        }

        space = BOOT_PAGE_SIZE - page_off;
        take = data_len - copied;
        if (take > space)
        {
            take = space;   /* 一帧跨页：先填满当前页，剩下的下一轮再写 */
        }

        /* 把本帧的 [copied, copied+take) 拷到页缓冲的 page_off 处 */
        memcpy(&s_page_buf[page_off], &data[copied], take);
        copied += take;       /* 本帧已处理字节数推进 */
        s_received += take;   /* App 总收字节数推进，同时也是 Flash 写偏移 */

        if ((s_received % BOOT_PAGE_SIZE) == 0u)
        {
            /* 页刚好填满：立即擦一页、写一页，不等 END。
             * 这样 RAM 里只需要 2 KB 页缓冲，不用缓存整个 App。 */
            if (BootFlash_WritePage(s_page_addr, s_page_buf, BOOT_PAGE_SIZE) != 0)
            {
                BootLog_Str("FLASH WRITE ERROR @");
                BootLog_Hex(s_page_addr);
                BootLog_Line();
                /* 前面已标记 UPDATING；这里再调一次是幂等兜底
                 * （已是 UPDATING 时 InvalidateMeta 会直接返回）。 */
                (void)BootFlash_InvalidateMeta();
                /* Flash 写失败：不能再继续收，回 WAIT 等上位机重新 START */
                s_state = BOOT_ST_WAIT;
                BootCore_SendAck(BOOT_ERR_FLASH, s_next_seq);
                return;
            }
        }
    }

    /* 整帧数据全部处理成功才推进序号；
     * 若上面 Flash 写失败已提前 return，状态回到 WAIT，上位机需重新 START。 */
    s_next_seq++;                    /* 这一帧收完，期望下一帧 */
    s_since_ack++;                   /* ACK 窗口计数 +1 */
    s_last_rx_ms = HAL_GetTick();    /* 刷新 5 秒断流计时 */

    /* 每收满 BOOT_ACK_EVERY 帧回一次 ACK；
     * 最后一帧（长度刚好到齐）也立刻回，避免上位机多等一个窗口。
     * 注意这里是“计数”，不是 seq % 8，这样丢帧重传后窗口不会错位。 */
    if ((s_since_ack >= BOOT_ACK_EVERY) || (s_received == s_expected_len))
    {
        BootCore_SendAck(BOOT_OK, s_next_seq);
    }
}

/**
 * @brief 处理 END：长度 -> 整包 CRC32 -> App 向量 -> 写 Meta VALID -> 跳转。
 *
 * END 是整包的“提交点”，检查按“先便宜后昂贵、先 RAM 后 Flash”排序：
 *   前置 A. 状态必须是 RECV（START 之后）；
 *   前置 B. END payload 必须正好 4 字节（整包 CRC32）；
 *   检查 1. 已收字节数 == START 声明的长度；
 *   落盘  . 把最后一页不足 2 KB 的尾部补 0xFF 写进 Flash；
 *   检查 2. 整包 CRC32 == END 里的期望值；
 *   检查 3. 0x08004000 处的 App 向量表合法；
 *   检查 4. 只有全部通过才把 Meta 写成 VALID。
 *
 * 前置检查失败（状态/帧长/总长）只回 NACK，不改变状态：
 * 上位机补完 DATA 或重发 END 仍可继续。
 * 落盘/校验失败（Flash/CRC/向量/Meta）则回到 WAIT 并保持 UPDATING：
 * 上位机必须重新从 START 开始，不能只重发 END。
 *
 * @param frame 收到的 END 帧（payload 前 4 字节为整包 CRC32）
 * @retval 无
 * @note 会擦写 Flash、写 Meta，成功后延迟 200 ms 并跳转 App（不返回）；
 *       只能在主循环调用，绝不能在中断里调用。
 */
static void BootCore_HandleEnd(const BootFrame *frame)
{
    uint32_t crc;

    /* 前置 A：只有 START 之后才允许 END。
     * 上电直接收到 END、或上次升级失败已回到 WAIT，都算命令乱序。 */
    if (s_state != BOOT_ST_RECV)
    {
        BootCore_SendAck(BOOT_ERR_STATE, s_next_seq);
        return;
    }
    /* 前置 B：END payload 固定 4 字节，只放整包 CRC32（小端）。
     * 长度不对说明上位机协议版本/帧格式和 Boot 不一致。 */
    if (frame->len != 4u)
    {
        BootCore_SendAck(BOOT_ERR_LEN, s_next_seq);
        return;
    }
    /* 检查 1：已收字节数必须等于 START 声明的 app_len。
     * 少收 -> 中间丢帧没补上；多收 -> 上位机发错文件或多发。
     * 这一项只读 RAM、不碰 Flash，失败代价最小。 */
    if (s_received != s_expected_len)
    {
        BootCore_SendAck(BOOT_ERR_LEN, s_next_seq);
        return;
    }

    /* END 才拿到整包 CRC；START 里没有 CRC（CAN 8 字节帧装不下），
     * 所以前面收 DATA 时只累积 s_crc，到这里才第一次比较。 */
    s_want_crc = BootCore_ReadLe32(&frame->payload[0]);

    /* 落盘：最后一页可能不足 2 KB，先补 0xFF 写掉。
     * 先落盘再校验的好处：CRC 通过时后面不需要再碰 Flash；
     * CRC 失败时也只是多写了一页，Meta 仍是 UPDATING，不会误跳。 */
    if (BootCore_FlushPartialPage() != 0)
    {
        (void)BootFlash_InvalidateMeta();   /* 保持 UPDATING，绝不写 VALID */
        s_state = BOOT_ST_WAIT;             /* 本次升级作废，等上位机重新 START */
        BootCore_SendAck(BOOT_ERR_FLASH, s_next_seq);
        return;
    }

    /* 检查 2：整包 CRC32。
     * 每帧 CRC16 只能证明“这一帧在线上没坏”，不能证明 Flash 写入、
     * 页拼接、上位机读文件都正确；这里对收到的所有 data 字节做最终验收。 */
    /* 把增量计算的中间值做最终取反，得到标准 CRC32 */
    crc = BootCrc32Finish(s_crc);
    if (crc != s_want_crc)
    {
        BootLog_Str("CRC ERROR got=");
        BootLog_Hex(crc);
        BootLog_Str(" want=");
        BootLog_Hex(s_want_crc);
        BootLog_Line();
        /* 已经写过 App 区，Meta 必须保持 UPDATING；
         * 回到 WAIT 后上位机要重新 START，不能只重发 END。 */
        (void)BootFlash_InvalidateMeta();   /* 兜底：确保 Meta 仍是 UPDATING */
        s_state = BOOT_ST_WAIT;             /* 停止本次升级 */
        BootCore_SendAck(BOOT_ERR_VERIFY, s_next_seq);
        return;
    }

    /* 检查 3：新固件必须自带合法的栈顶/复位向量。
     * CRC 对只说明“字节和上位机文件一致”；如果文件本身链接在
     * 0x08000000 或是空白镜像，跳过去会直接跑飞，所以还要看向量表。 */
    if (BootJump_IsAppValid() == 0)
    {
        BootLog_Str("APP VECTOR INVALID");
        BootLog_Line();
        (void)BootFlash_InvalidateMeta();   /* 兜底：确保 Meta 仍是 UPDATING */
        s_state = BOOT_ST_WAIT;             /* 不跳转，回等待态 */
        BootCore_SendAck(BOOT_ERR_VERIFY, s_next_seq);
        return;
    }

    {
        BootMeta meta;

        /* 检查 4：只有长度、CRC、App 向量全部通过，才把 Meta 写成 VALID。
         * 这是“这份 App 可以被跳转”的唯一凭证。 */
        memset(&meta, 0, sizeof(meta));      /* magic/version/check 由 WriteMeta 自动补齐 */
        meta.state = BOOT_META_STATE_VALID;  /* UPDATING -> VALID，下次上电允许跳转 */
        meta.app_len = s_received;           /* 实际写入字节数（此时 == s_expected_len） */
        meta.app_crc = crc;                  /* 整包 CRC32，下次上电可复验 */

        /* WriteMeta 内部是“擦 Meta 页 -> 按半字写 24 字节”。
         * 若擦完/写到一半掉电，ReadMeta 会返回空白(1)或损坏(2)，
         * 下次上电不会误跳；这里失败时再补一次 UPDATING 作为兜底。 */
        if (BootFlash_WriteMeta(&meta) != 0)
        {
            (void)BootFlash_InvalidateMeta();   /* VALID 没写成功，退回 UPDATING */
            s_state = BOOT_ST_WAIT;             /* 不跳转，等下次重新升级 */
            BootCore_SendAck(BOOT_ERR_FLASH, s_next_seq);
            return;
        }
    }

    /* 全部检查通过：新 App 已完整落盘，状态机进入 DONE。 */
    s_state = BOOT_ST_DONE;            /* 标记完成，Task 里 LED 常亮 */
    BootCore_SendAck(BOOT_OK, s_next_seq);  /* 告诉上位机 END 已验收 */
    BootLog_Str("UPDATE OK len=");
    BootLog_Dec(s_received);
    BootLog_Str(" crc=");
    BootLog_Hex(crc);
    BootLog_Line();

    /* 给上位机一点时间收完最后一条 ACK（UART 发送是阻塞的，
     * 这里再留 200 ms 余量），然后关中断、切向量表、跳 App。
     * BootJump_ToApp() 正常不返回；若返回说明 App 执行异常。 */
    HAL_Delay(200u);
    BootJump_ToApp();
}

/**
 * @brief 处理 ABORT：停止本次升级，回到等待 START。
 *
 * 如果已经写过 App（s_meta_dirty=1），Meta 已经是 UPDATING，保持不动；
 * 如果还没写第一帧 DATA，Meta 仍指向旧 App，不额外破坏它。
 *
 * @param 无
 * @retval 无
 * @note 可能擦写 Meta（20~40 ms）并阻塞发送 ACK；只在主循环调用。
 */
static void BootCore_HandleAbort(void)
{
    /* 只有真的写过 App 才需要保证 Meta=UPDATING；
     * 如果只发了 START 还没写数据，旧 App 仍然完整，不必动 Meta。 */
    if ((s_state == BOOT_ST_RECV) && (s_meta_dirty != 0u))
    {
        (void)BootFlash_InvalidateMeta();
    }
    BootCore_ResetRx();            /* 清掉本次接收的 seq/CRC/页缓冲 */
    s_state = BOOT_ST_WAIT;        /* 回到等待 START 的状态 */
    /* 重新开始 3 秒等待窗口，给上位机重新 START 的机会 */
    s_boot_ms = HAL_GetTick();
    BootLog_Str("ABORT");
    BootLog_Line();
    BootCore_SendAck(BOOT_OK, 0u); /* ABORT 已处理，next_seq 归零 */
}

/**
 * @brief 命令分发：把一帧交给对应的处理函数。
 *
 * 未知命令回 BOOT_ERR_STATE，让上位机知道协议对不上，
 * 而不是静默丢弃导致“一直等 ACK”。
 *
 * @param frame 从传输层取到的完整帧
 * @retval 无
 * @note 分发的处理函数可能擦写 Flash/跳转 App，只能在主循环调用。
 */
static void BootCore_HandleFrame(const BootFrame *frame)
{
    switch (frame->cmd)
    {
    case BOOT_CMD_START:
        BootCore_HandleStart(frame);
        break;

    case BOOT_CMD_DATA:
        BootCore_HandleData(frame);
        break;

    case BOOT_CMD_END:
        BootCore_HandleEnd(frame);
        break;

    case BOOT_CMD_ABORT:
        BootCore_HandleAbort();
        break;

    case BOOT_CMD_PING:
        /* 上位机丢帧/不确定进度时查询期望序号：原样回 next_seq 即可 */
        BootCore_SendAck(BOOT_OK, s_next_seq);
        break;

    default:
        /* 未知命令不静默丢弃：回 NACK，避免上位机一直等 ACK 超时 */
        BootCore_SendAck(BOOT_ERR_STATE, s_next_seq);
        break;
    }
}

/**
 * @brief 检查 App 向量表是否像一份可执行的固件。
 *
 * Cortex-M 的向量表前 8 字节：
 *   [0] 初始 MSP
 *   [1] Reset_Handler
 *
 * 规则：
 *   1. MSP 必须在 0x20000000~0x2000C000，且 4 字节对齐；
 *   2. Reset_Handler 必须落在 App 区；
 *   3. Reset_Handler 的 bit0 必须为 1（Thumb 地址）。
 *
 * 这不能证明固件业务正确，但能挡住：
 *   - 链接在 0x08000000 的 App 被误发到 0x08004000；
 *   - 空白 Flash（0xFFFFFFFF）；
 *   - 明显跑飞的向量。
 *
 * @param 无
 * @retval 1=像一份可执行的 App；0=不合法
 * @note 只读 8 字节向量表，无阻塞、不写 Flash；任意上下文可调用。
 */
int BootJump_IsAppValid(void)
{
    /* 向量表第 0 项 = 初始 MSP，第 1 项 = Reset_Handler */
    uint32_t stack_ptr = *(volatile uint32_t *)BOOT_APP_BASE;
    uint32_t reset_pc = *(volatile uint32_t *)(BOOT_APP_BASE + 4u);

    /* 检查 1：MSP 必须在 SRAM 范围内，且 4 字节对齐（栈按字访问） */
    if ((stack_ptr < BOOT_RAM_BASE) || (stack_ptr > BOOT_RAM_END) ||
        ((stack_ptr & 3u) != 0u))
    {
        return 0;   /* 栈顶不像 RAM 地址：空白 Flash 或链接错地址 */
    }
    /* 检查 2：Reset_Handler 必须落在 App 区，不能指回 Boot 或越过 Meta */
    if ((reset_pc < BOOT_APP_BASE) ||
        (reset_pc >= (BOOT_APP_BASE + BOOT_APP_MAX_SIZE)))
    {
        return 0;   /* 复位向量不在 App 区：可能发错了固件 */
    }
    /* 检查 3：Cortex-M 只执行 Thumb 指令，地址 bit0 必须为 1 */
    if ((reset_pc & 1u) == 0u)
    {
        return 0; /* Cortex-M 只认 Thumb 地址 */
    }

    return 1;       /* 三项都通过，可以认为“像一份可执行的 App” */
}

/**
 * @brief 从 Bootloader 跳转到 App。
 *
 * 顺序不能乱：
 *   1. 关中断：跳转过程中不能再进 Boot 的中断；
 *   2. 清 NVIC 使能/挂起：防止 App 一开中断就进旧中断；
 *   3. 停 SysTick：App 会按自己的时钟重新配置；
 *   4. HAL_DeInit()：注销 HAL 内部状态；
 *   5. VTOR = 0x08004000：中断向量切到 App；
 *   6. MSP = App 初始栈顶；
 *   7. DSB/ISB 后跳到 App 的 Reset_Handler。
 *
 * 正常情况下不会返回；如果 App 又跑回来，说明 App 本身有问题。
 *
 * @param 无
 * @retval 无（正常不返回；若 App 入口返回则死在末尾死循环）
 * @note 会关中断、清 NVIC、停 SysTick、HAL_DeInit 并重设 VTOR/MSP；
 *       只能在主循环调用，调用后 Bootloader 不再运行。
 */
void BootJump_ToApp(void)
{
    uint32_t stack_ptr = *(volatile uint32_t *)BOOT_APP_BASE;        /* App 初始 MSP */
    uint32_t reset_pc = *(volatile uint32_t *)(BOOT_APP_BASE + 4u);  /* App 复位向量 */
    void (*app_entry)(void) = (void (*)(void))reset_pc;              /* 转成函数指针 */

    __disable_irq();   /* 1. 先关总中断：跳转过程中不能再进 Boot 的中断 */

    /* 2. 清掉所有 NVIC 使能和挂起位，防止 App 一开中断就进 Boot 的旧中断。
     * F103 实际只有 2 个 NVIC 使能/挂起寄存器，但循环 8 次覆盖
     * Cortex-M 最大 240 个中断，代码量几乎不变，换芯片也不用改。 */
    for (uint32_t i = 0; i < 8u; i++)
    {
        NVIC->ICER[i] = 0xFFFFFFFFu;   /* 关掉这一组所有中断 */
        NVIC->ICPR[i] = 0xFFFFFFFFu;   /* 清掉这一组所有挂起标志 */
    }

    /* 3. 停掉 SysTick：App 会按自己的时钟重新初始化 HAL 时基 */
    SysTick->CTRL = 0u;   /* 关闭计数器 */
    SysTick->LOAD = 0u;   /* 清重装载值 */
    SysTick->VAL = 0u;    /* 清当前计数值 */

    (void)HAL_DeInit();   /* 4. 注销 HAL 全局状态，避免 App 再初始化时冲突 */

    /* VTOR 切到 App 的向量表，MSP 换成 App 的初始栈顶。
     * reset_pc 的 bit0=1 是 Thumb 标志，函数指针调用时编译器会生成
     * BX/BLX 指令，硬件会自动处理 bit0，不需要手工清掉。 */
    SCB->VTOR = BOOT_APP_BASE;   /* 5. 中断向量表切到 App 的 0x08004000 */
    __set_MSP(stack_ptr);        /* 6. 栈指针换成 App 的初始 MSP */
    __DSB();                     /* 等上面的写操作真正完成 */
    __ISB();                     /* 清流水线，后面的取指使用新配置 */

    app_entry();                 /* 7. 跳到 App 的 Reset_Handler */

    /* 正常永远不会到这里；如果 App 的 Reset_Handler 返回了，
     * 说明 App 自己有问题，停在这里方便调试器 attach。 */
    for (;;)
    {
    }
}

/**
 * @brief 上电初始化：LED、Meta、BKP 请求、3 秒等待判断。
 *
 * 决策表：
 *   Meta=VALID + App 向量合法 + 没有 BKP 请求 -> 允许 3 秒后跳 App；
 *   Meta=空白  + App 向量合法                 -> 允许 3 秒后跳 App（SWD 直接烧的）；
 *   Meta=UPDATING/损坏、App 向量非法、BKP 请求 -> 停在 Boot 等升级。
 *
 * BKP_DR1 是 App 给 Boot 留的“请求升级”信箱：
 *   App 写 0xB007 再复位，Boot 读到后强制等待，不自动跳 App。
 *   读完立即清零，避免下次上电又误判。
 *
 * @param 无
 * @retval 无
 * @note 只在 main() 初始化阶段调用一次；内部读 Meta/BKP 并配置 LED，
 *       不长时间阻塞，但涉及外设时钟，不能放在中断里。
 */
void BootCore_Init(void)
{
    GPIO_InitTypeDef gpio = {0};   /* 先清零，避免未用字段是栈上随机值 */

    /* 调试灯：PC1。等待升级时闪烁，接收中常亮，出错时常灭 */
    __HAL_RCC_GPIOC_CLK_ENABLE();          /* 开 GPIOC 时钟，否则 PC1 配置不生效 */
    gpio.Pin = GPIO_PIN_1;                 /* 只配置 PC1 */
    gpio.Mode = GPIO_MODE_OUTPUT_PP;       /* 推挽输出 */
    gpio.Speed = GPIO_SPEED_FREQ_LOW;      /* 普通速度即可 */
    HAL_GPIO_Init(GPIOC, &gpio);
    HAL_GPIO_WritePin(GPIOC, GPIO_PIN_1, GPIO_PIN_RESET);  /* 上电先灭灯 */

    {
        /* 读 Meta 页：0=合法，1=空白，2=损坏 */
        int meta_ret = BootFlash_ReadMeta(&s_meta);
        s_meta_blank = (uint8_t)(meta_ret == 1);  /* 兼容字段：是否空白 */
        s_meta_state = (uint8_t)meta_ret;         /* 保存原始结果，后面决策用 */
    }
    s_state = BOOT_ST_WAIT;   /* 上电先停在等待态，等 START 或 3 秒超时 */
    s_force_wait = 0u;        /* 默认没有 App 请求升级 */
    s_can_jump = 0u;          /* 默认不允许跳，等下面统一计算 */

    /* App 写 BKP_DR1=0xB007 再复位，Boot 就停在升级模式 */
    __HAL_RCC_PWR_CLK_ENABLE();       /* 开电源接口时钟 */
    __HAL_RCC_BKP_CLK_ENABLE();       /* 开备份域时钟 */
    HAL_PWR_EnableBkUpAccess();       /* 允许写 BKP 寄存器 */
    if (BKP->DR1 == BOOT_BKP_MAGIC)
    {
        s_force_wait = 1u;   /* 置位：本次上电强制停在升级模式 */
        /* 读完立即清标志：只对这一次复位有效，避免下次上电又被强制留在 Boot */
        BKP->DR1 = 0u;
    }

    s_boot_ms = HAL_GetTick();       /* 记录上电/进入 WAIT 的时刻 */
    s_last_rx_ms = s_boot_ms;        /* 还没有收过帧，断流计时从这里开始 */

    {
        /* App 向量 + Meta 状态 + BKP 请求，三者共同决定本次能否自动跳 App */
        int app_valid = BootJump_IsAppValid();  /* 1=0x08004000 处向量像 App */
        int meta_ok = 0;                        /* 默认“不信任”，逐个条件放行 */

        if (s_meta_state == 1u)
        {
            /* 空白 Meta：SWD 直接烧过 App，允许跳 */
            meta_ok = 1;   /* 放行：没有升级记录时以 App 向量为准 */
        }
        else if (s_meta_state == 0u)
        {
            /* Meta 合法还要再查字段范围：check 只能发现“写坏了”，
             * 不能保证 app_len 落在 App 区内，所以这里再做一次边界检查。 */
            /* 三个条件都满足才放行：状态 VALID、长度非 0、长度不越界 */
            meta_ok = (s_meta.state == BOOT_META_STATE_VALID) &&
                      (s_meta.app_len > 0u) &&
                      (s_meta.app_len <= BOOT_APP_MAX_SIZE);
        }
        /* s_meta_state == 2（损坏）时 meta_ok 保持 0，停在升级模式 */

        /* 最终决策：App 向量合法 + Meta 可信 + 没有 BKP 升级请求，
         * 三者同时成立才允许 3 秒后自动跳 App。 */
        s_can_jump = (uint8_t)((app_valid != 0) && (meta_ok != 0) &&
                               (s_force_wait == 0u));
    }

    {
        /* 把本次上电的决策原因打出来：app/meta/jump，
         * 现场不接调试器也能判断为什么停在 Boot 或直接进 App。 */
        const char *meta_text;

        if (s_meta_state == 1u)
        {
            meta_text = "blank";
        }
        else if (s_meta_state == 2u)
        {
            meta_text = "corrupt";
        }
        else
        {
            meta_text = (s_meta.state == BOOT_META_STATE_VALID) ? "valid" : "updating";
        }

        /* 这里再调一次 IsAppValid 只是为了打印，不影响上面的决策结果 */
        BootLog_Str("bootloader start | app=");
        BootLog_Str(BootJump_IsAppValid() ? "valid" : "invalid");
        BootLog_Str(" meta=");
        BootLog_Str(meta_text);
        BootLog_Str(" jump=");
    }
    BootLog_Dec(s_can_jump);   /* 打印 0/1：本次是否允许 3 秒后自动跳 */
    BootLog_Line();
}

/**
 * @brief 主循环任务：取帧、分发、处理超时和 LED。
 *
 * 这个函数必须非阻塞：Poll 只从环形缓冲取一帧，
 * 没有帧就立刻返回，让主循环继续跑。
 *
 * 三个状态下的行为：
 *   WAIT：3 秒内没 START 且允许跳 -> 跳 App；LED 100 ms 闪；
 *   RECV：LED 常亮；5 秒没有新帧 -> 作废本次接收，回 WAIT；
 *   DONE：LED 常亮，等待跳转（正常不会停在这里）。
 *
 * @param 无
 * @retval 无
 * @note 自身不阻塞（Poll 非阻塞），但处理帧时可能擦写 Flash 并跳转 App；
 *       只能在主循环调用，绝不能在中断里调用。
 */
void BootCore_Task(void)
{
    BootFrame frame;
    /* 非阻塞取帧：没有数据就返回 0，绝不能在这里死等 */
    int got = g_bootPort.Poll(&frame);

    if (got > 0)
    {
        /* Poll 已经按帧头/长度/CRC16 过滤过，这里拿到的都是完整帧 */
        s_last_rx_ms = HAL_GetTick();   /* 收到任何帧都算“还活着”，刷新断流计时 */
        BootCore_HandleFrame(&frame);   /* 按 cmd 分发到 START/DATA/END/ABORT/PING */
    }

    if (s_state == BOOT_ST_WAIT)
    {
        /* 上电后给上位机 3 秒窗口；没有 START 且允许跳，就进 App。
         * s_can_jump 在 Init 里算好；一旦本次升级写过 Flash 会被清 0。 */
        if ((s_can_jump != 0u) &&
            ((HAL_GetTick() - s_boot_ms) >= BOOT_WAIT_START_MS))
        {
            BootLog_Str("timeout, jump to app");
            BootLog_Line();
            BootJump_ToApp();   /* 不返回：跳过去后 Boot 就结束了 */
        }

        /* 100 ms 闪灯，提示还在等待升级命令 */
        if (((HAL_GetTick() / 100u) & 1u) != 0u)
        {
            HAL_GPIO_WritePin(GPIOC, GPIO_PIN_1, GPIO_PIN_SET);
        }
        else
        {
            HAL_GPIO_WritePin(GPIOC, GPIO_PIN_1, GPIO_PIN_RESET);
        }
    }
    else if (s_state == BOOT_ST_RECV)
    {
        HAL_GPIO_WritePin(GPIOC, GPIO_PIN_1, GPIO_PIN_SET);   /* 接收中：LED 常亮 */

        /* 接收中 5 秒没有新帧：认为上位机断了/卡死。
         * 只有真的写过 App 才需要保持 Meta=UPDATING；
         * 如果只是发了 START 还没写数据，旧 App 仍然完整。 */
        if ((HAL_GetTick() - s_last_rx_ms) > BOOT_RX_TIMEOUT_MS)
        {
            BootLog_Str("rx timeout, abort");
            BootLog_Line();
            if (s_meta_dirty != 0u)
            {
                /* 已经写过 App：确保 Meta 仍是 UPDATING，掉电也不会跳半截 */
                (void)BootFlash_InvalidateMeta();
            }
            BootCore_ResetRx();          /* 清掉本次接收的 seq/CRC/页缓冲 */
            s_state = BOOT_ST_WAIT;      /* 回到等待 START */
            s_boot_ms = HAL_GetTick();   /* 重新给上位机 3 秒窗口 */
        }
    }
    else
    {
        /* DONE（或未知状态）：LED 常亮，等 HandleEnd 里的延时结束并跳转 */
        HAL_GPIO_WritePin(GPIOC, GPIO_PIN_1, GPIO_PIN_SET);
    }
}
