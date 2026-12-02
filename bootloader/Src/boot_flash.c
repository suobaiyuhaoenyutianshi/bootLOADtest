/**
 * @file    boot_flash.c
 * @brief   STM32F103 内部 Flash 的页擦除、半字写入，以及升级 Meta 管理。
 *
 * 硬件事实（F103RCT6，高密度）：
 *   - Flash 总大小 256 KB，页大小 2 KB；
 *   - 只能按“半字（16 位）”编程；
 *   - 写之前必须先擦除，擦除后整页变成 0xFF；
 *   - 擦一页要 20~40 ms，期间 CPU 会停，所以不能每收到一个字节就擦一次。
 *
 * 本文件的两个职责：
 *   1. 把 App 页写进去（BootFlash_WritePage）；
 *   2. 维护最后一页 Meta（BootFlash_ReadMeta / WriteMeta / InvalidateMeta）。
 *
 * Meta 不是“可有可无的配置”，它是掉电安全的保险：
 *   - 升级开始时写 UPDATING；
 *   - 升级成功、CRC 和 App 向量都校验通过后写 VALID；
 *   - 中途掉电，Boot 读到 UPDATING，就不会跳到半截 App。
 *
 * 逻辑主线：
 *   BootCore_Init() -> ReadMeta() 决定能否跳 App
 *   -> HandleData() -> InvalidateMeta() + WritePage() 逐页落盘
 *   -> HandleEnd() -> FlushPartialPage() -> WriteMeta(VALID)。
 */

#include "boot_flash.h"

#include <string.h>
#include "stm32f1xx_hal.h"

/* 用于校验 Meta 自身有没有写坏的异或常量。
 * 不用 CRC32 是为了让 Meta 写入尽量短：Meta 只有 24 字节，
 * 一个异或已经足够发现“空白/半写/明显损坏”。 */
#define BOOT_META_CHECK_XOR  0xA5A5A5A5u

/**
 * @brief 计算 Meta 的自校验值。
 *
 * check = magic ^ version ^ state ^ app_len ^ app_crc ^ 常量
 * 任意一个字段变化，check 都会变化。
 *
 * @param meta 待校验的 Meta
 * @retval 5 个字段与常量异或后的 32 位校验值
 * @note 纯 RAM 计算，无阻塞，任意上下文可调用。
 */
static uint32_t BootMeta_Check(const BootMeta *meta)
{
    return meta->magic ^ meta->version ^ meta->state ^
           meta->app_len ^ meta->app_crc ^ BOOT_META_CHECK_XOR;
}

/**
 * @brief 判断地址是不是“App 区的页首地址”。
 *
 * 这个检查是安全边界：
 *   - 不允许写 Boot 区（0x08000000~0x08003FFF），否则会把自己擦掉；
 *   - 不允许越过 Meta 页；
 *   - 地址必须 2 KB 对齐，因为 F103 按页擦除。
 *
 * @param addr 待检查的 Flash 地址
 * @retval 1=是 App 区内的合法页首；0=越界/落在 Boot 区/未对齐
 * @note 纯地址判断，无阻塞，任意上下文可调用。
 */
static int BootFlash_IsAppPage(uint32_t addr)
{
    if ((addr < BOOT_APP_BASE) || (addr >= BOOT_META_ADDR))
    {
        return 0;
    }
    return (((addr - BOOT_APP_BASE) % BOOT_PAGE_SIZE) == 0u) ? 1 : 0;
}

/**
 * @brief 擦除一页 Flash。
 *
 * @param addr 页首地址（2 KB 对齐）
 * @return 0=成功，-1=参数错误或擦除失败
 *
 * 允许擦 App 页，也允许擦 Meta 页；Boot 区永远不允许擦。
 * HAL 的擦除流程：
 *   HAL_FLASH_Unlock()
 *   -> FLASH_EraseInitTypeDef 填类型/页地址/页数
 *   -> HAL_FLASHEx_Erase()
 *   -> HAL_FLASH_Lock()
 *
 * @param addr 页首地址（2 KB 对齐）
 * @retval 0=成功；-1=参数错误或擦除失败
 * @note 擦一页约 20~40 ms，期间 CPU 停住；只能在主循环调用，
 *       绝不能在中断里调用。Boot 区永远不允许擦。
 */
int BootFlash_ErasePage(uint32_t addr)
{
    FLASH_EraseInitTypeDef erase;   /* HAL 的擦除参数结构 */
    uint32_t page_error = 0;        /* HAL 输出：出错的页地址；这里不细分 */
    HAL_StatusTypeDef status;       /* HAL_OK / HAL_ERROR / HAL_TIMEOUT */

    /* 安全边界：只允许擦 App 页或 Meta 页，Boot 区永远不能碰。
     * 地址非法就直接返回 -1，下面的 HAL 调用不会发生。 */
    if ((BootFlash_IsAppPage(addr) == 0) && (addr != BOOT_META_ADDR))
    {
        return -1;
    }

    (void)HAL_FLASH_Unlock();   /* 解锁 Flash 控制寄存器，才能擦除 */

    memset(&erase, 0, sizeof(erase));
    erase.TypeErase = FLASH_TYPEERASE_PAGES; /* 页擦除，不是整片擦除 */
    erase.Banks = FLASH_BANK_1;              /* F103 只有 BANK1 */
    erase.PageAddress = addr;                /* 要擦的页首地址 */
    erase.NbPages = 1;                       /* 只擦 1 页（2 KB） */

    status = HAL_FLASHEx_Erase(&erase, &page_error);
    (void)HAL_FLASH_Lock();     /* 不管成功失败都重新上锁 */

    return (status == HAL_OK) ? 0 : -1;   /* 0=成功，-1=失败 */
}

/**
 * @brief 擦除并写入一页 App 数据。
 *
 * @param addr App 页首地址（2 KB 对齐）
 * @param data 数据
 * @param len  有效字节数（<= 2 KB；不足一页的剩余部分保持 0xFF）
 * @return 0=成功，-1=失败
 *
 * 为什么每次写页都要先擦：
 *   F103 的 Flash 只能把 1 写成 0，不能把 0 写回 1；
 *   只有擦除能把整页恢复成 1。升级是新固件覆盖旧固件，
 *   所以每页必须先擦后写。
 *
 * 为什么按半字写：
 *   这是 F103 的编程粒度。奇数长度最后补 0xFF，
 *   保证最后一个半字也有完整两个字节。
 *
 * 注意擦除和编程的粒度不同：
 *   - 擦除：固定 2 KB 整页，不能只擦页的一部分；
 *   - 编程：2 字节半字，可以只写前 len 字节。
 * 所以 len < 2 KB 时，本函数仍是“整页擦除 + 只编程前 len 字节”，
 * 页内剩余部分不编程，保持擦除态 0xFF。
 *
 * @param addr App 页首地址（2 KB 对齐）
 * @param data 数据源，不能为 NULL
 * @param len  有效字节数（<= 2 KB）
 * @retval 0=成功；-1=参数非法、擦除失败或编程中途失败
 * @note 先擦后写，整页耗时 20~40 ms；只能在主循环调用，不能进中断。
 */
int BootFlash_WritePage(uint32_t addr, const uint8_t *data, uint16_t len)
{
    HAL_StatusTypeDef status = HAL_OK;   /* 默认成功，任何一步失败再改写 */

    /* 参数检查：data 不能为空、len 不能超过一页、地址必须是 App 页 */
    if ((data == NULL) || (len > BOOT_PAGE_SIZE) || (BootFlash_IsAppPage(addr) == 0))
    {
        return -1;
    }
    /* 先擦整页：擦完整页变成 0xFF，后面的编程才有意义 */
    if (BootFlash_ErasePage(addr) != 0)
    {
        return -1;
    }

    (void)HAL_FLASH_Unlock();   /* 解锁后才能编程 */

    /* i 按 2 递增：F103 的编程粒度是半字（16 位） */
    for (uint16_t i = 0; i < len; i += 2u)
    {
        /* F103 按半字编程：低字节在前、高字节在后；
         * 奇数长度时最后一个半字的高字节保持 0xFF（与擦除态一致）。 */
        uint16_t half = 0xFFFFu;

        half = data[i];
        if ((uint32_t)i + 1u < len)
        {
            half |= (uint16_t)((uint16_t)data[i + 1u] << 8);
        }

        /* 写一个半字到 addr+i；失败就没必要继续写后面的字节 */
        status = HAL_FLASH_Program(FLASH_TYPEPROGRAM_HALFWORD, addr + i, half);
        if (status != HAL_OK)
        {
            break;   /* 立即停止，函数返回 -1 让上层作废本次升级 */
        }
    }

    (void)HAL_FLASH_Lock();   /* 编程结束，重新上锁 */

    return (status == HAL_OK) ? 0 : -1;   /* 0=整页成功，-1=中途失败 */
}

/**
 * @brief 读取并校验 Meta。
 *
 * @param meta 输出结构
 * @return 0=合法；1=整页空白；2=损坏
 *
 * 三种状态的意义：
 *   0 合法   -> 如果 state=VALID 且 App 向量正常，可以跳 App；
 *   1 空白   -> 用户用 ST-Link 直接烧过 App，还没走过升级流程，
 *               允许把“App 向量合法”当作可跳转；
 *   2 损坏   -> 不能信任，必须停在升级模式，等待重新升级。
 *
 * @param meta 输出结构；为 NULL 时直接返回 1
 * @retval 0=合法；1=整页空白；2=损坏
 * @note 只读 Flash + RAM 校验，无阻塞，任意上下文可调用；
 *       返回 1/2 时会把 *meta 清零。
 */
int BootFlash_ReadMeta(BootMeta *meta)
{
    const BootMeta *flash_meta = (const BootMeta *)BOOT_META_ADDR;

    if (meta == NULL)
    {
        return 1;
    }

    /* 先把输出清零：即使后面返回 1/2，调用者拿到的 meta 也是确定的 0，
     * 不会读到栈上的随机值。
     * 注意：BOOT_META_STATE_UPDATING 的值正好是 0，所以调用者必须先看
     * 本函数的返回值，确认 Meta 可信后，meta.state 才有意义。 */
    memset(meta, 0, sizeof(*meta));

    if (flash_meta->magic == 0xFFFFFFFFu)
    {
        return 1; /* 空白页：没有写过 Meta */
    }
    if ((flash_meta->magic != BOOT_META_MAGIC) ||
        (flash_meta->version != BOOT_META_VERSION) ||
        (flash_meta->check != BootMeta_Check(flash_meta)))
    {
        return 2; /* 写过但内容损坏 */
    }

    *meta = *flash_meta;
    return 0; /* 0 = Meta 合法，*meta 已填好 */
}

/**
 * @brief 擦除 Meta 页并写入一份新 Meta。
 *
 * @param meta 待写内容（magic/version/check 会在这里自动补齐）
 * @return 0=成功，-1=失败
 *
 * 写入顺序：先擦整页，再按半字写 24 字节。
 * 如果擦除或写入中途掉电，Meta 可能是空白或半写；
 * 下次启动 BootFlash_ReadMeta() 会返回 1 或 2，Boot 不会误跳。
 *
 * @param meta 待写内容（magic/version/check 会在这里自动补齐）
 * @retval 0=成功；-1=参数为空、擦除失败或编程失败
 * @note 先擦 Meta 页再按半字写，耗时 20~40 ms；只能在主循环调用。
 */
int BootFlash_WriteMeta(const BootMeta *meta)
{
    BootMeta copy;                  /* 本地副本：不改调用者传进来的结构体 */
    const uint8_t *bytes;           /* 把副本当字节数组，方便按半字取 */
    HAL_StatusTypeDef status = HAL_OK;

    if (meta == NULL)
    {
        return -1;
    }

    copy = *meta;                             /* 复制调用者的字段 */
    copy.magic = BOOT_META_MAGIC;             /* 强制写成本版本的魔术字 */
    copy.version = BOOT_META_VERSION;         /* 强制写成本版本号 */
    copy.check = BootMeta_Check(&copy);       /* 最后算自校验，覆盖前面所有字段 */

    /* 先擦 Meta 页：不擦无法把 0 写回 1 */
    if (BootFlash_ErasePage(BOOT_META_ADDR) != 0)
    {
        return -1;
    }

    bytes = (const uint8_t *)&copy;   /* 按字节遍历这 24 字节 */
    (void)HAL_FLASH_Unlock();         /* 解锁后才能编程 */

    /* sizeof(BootMeta)=24 是偶数，bytes[i+1] 不会越界；
     * 同样按半字拼装，和 Flash 编程粒度一致。 */
    for (uint16_t i = 0; i < sizeof(copy); i += 2u)
    {
        uint16_t half = (uint16_t)((uint16_t)bytes[i] | ((uint16_t)bytes[i + 1u] << 8));
        status = HAL_FLASH_Program(FLASH_TYPEPROGRAM_HALFWORD, BOOT_META_ADDR + i, half);
        if (status != HAL_OK)
        {
            break;   /* 半写失败：Meta 可能变成“损坏”，下次上电不会误跳 */
        }
    }

    (void)HAL_FLASH_Lock();   /* 写完重新上锁 */

    return (status == HAL_OK) ? 0 : -1;   /* 0=Meta 写成功，-1=失败 */
}

/**
 * @brief 把 Meta 标记为 UPDATING（升级进行中）。
 *
 * 调用时机：收到第一帧真正要写 Flash 的 DATA 之前。
 * 这样：
 *   - START 后直接掉电/ABORT，旧 App 还是完整的，可以继续跳旧 App；
 *   - 一旦开始写 App，Meta 已经是 UPDATING，掉电后不会跳半截程序。
 *
 * “作废”不是把 Meta 擦掉，而是把 state 改成 UPDATING（=0）：
 * 让 BootCore_Init() 下次上电时认为 App 不可信，不自动跳转。
 *
 * @param 无
 * @retval 0=成功（原本已是 UPDATING 也算成功）；-1=写 Flash 失败
 * @note 幂等；最坏情况要擦写 Meta 页（20~40 ms），只能在主循环调用，
 *       不能在中断里调用。
 */
int BootFlash_InvalidateMeta(void)
{
    BootMeta meta;

    /* 先读一次 Meta，判断“是不是已经处于 UPDATING”：
     *
     *   BootFlash_ReadMeta(&meta) == 0
     *       -> Meta 页里是一条合法记录（magic/version/check 都对）；
     *          返回 1=空白页，2=损坏，都不是 0。
     *
     *   meta.state == BOOT_META_STATE_UPDATING
     *       -> 这条合法记录的状态已经是“升级中”。
     *
     * 两个条件同时成立，说明目标状态已经达成，直接返回 0：
     *   - 不需要再擦一次 Meta 页（擦除要 20~40 ms，还损耗 Flash）；
     *   - 本函数因此是“幂等”的：调用一次和调用十次结果一样。
     *
     * 注意 && 的顺序很重要：先确认 ReadMeta == 0，再看 state。
     * 因为 ReadMeta 返回 1/2 时会把 meta 清零，而 UPDATING 的值正好是 0；
     * 如果不先确认“记录可信”，就可能把“空白/损坏”误判成“已经是 UPDATING”。
     */
    if ((BootFlash_ReadMeta(&meta) == 0) &&
        (meta.state == BOOT_META_STATE_UPDATING))
    {
        return 0;
    }

    /* 能走到这里只有两种情况：
     *   1. Meta 合法但 state=VALID（上次升级留下的旧记录）-> 要改成 UPDATING；
     *   2. Meta 空白(1)或损坏(2)（没有可信记录）-> 直接重写成 UPDATING。
     * 两种情况都统一：清零结构体，只填 state=UPDATING，
     * magic/version/check 由 BootFlash_WriteMeta() 自动补齐。 */
    memset(&meta, 0, sizeof(meta));
    meta.state = BOOT_META_STATE_UPDATING;

    /* 擦 Meta 页并写入 24 字节；0=成功，-1=失败 */
    return BootFlash_WriteMeta(&meta);
}
