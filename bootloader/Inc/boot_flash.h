/**
 * @file    boot_flash.h
 * @brief   F103 内部 Flash 页擦写 + 升级 Meta 管理。
 *
 * 硬件约束（STM32F103RCT6）：
 *   - 页大小 2 KB；
 *   - 只能按半字（16 位）编程；
 *   - 写前必须擦除，擦除后整页为 0xFF；
 *   - 擦一页 20~40 ms，不能在中断里做。
 *
 * Meta 放在最后一页（0x0803F800），记录：
 *   - 这次 App 的长度；
 *   - 整包 CRC32；
 *   - 当前状态：UPDATING / VALID。
 *
 * 掉电安全的核心：
 *   升级开始 -> Meta=UPDATING；
 *   升级成功 -> Meta=VALID；
 *   中途掉电 -> Boot 读到 UPDATING，拒绝跳转。
 *
 * 逻辑主线：
 *   HandleData() 首页 -> InvalidateMeta() 写 UPDATING
 *   -> WritePage() 逐页擦写
 *   -> HandleEnd() 校验通过 -> WriteMeta(VALID) -> 跳 App。
 *   ReadMeta() 只在 BootCore_Init() 里调用一次，决定本次能否跳转。
 */

#ifndef BOOT_FLASH_H
#define BOOT_FLASH_H

#include "boot.h"

/* Meta.state 的取值 */
#define BOOT_META_STATE_UPDATING  0u  /* 正在升级，App 不可信 */
#define BOOT_META_STATE_VALID     1u  /* 升级完成且校验通过 */

/**
 * @brief Meta 页内容（24 字节）。
 *
 * 字段顺序固定，直接按结构体写入/读出；
 * check 用来发现空白页之外的“半写/损坏”。
 */
typedef struct
{
    uint32_t magic;     /* "BOOT" */
    uint32_t version;   /* 结构体版本，升级格式时递增 */
    uint32_t state;     /* BOOT_META_STATE_UPDATING / VALID */
    uint32_t app_len;   /* App 有效字节数 */
    uint32_t app_crc;   /* 整包 CRC32 */
    uint32_t check;     /* 前 5 个字段异或 0xA5A5A5A5 */
} BootMeta;

/**
 * @brief 擦除一页 Flash。
 *
 * @param addr 页首地址（2 KB 对齐；App 区或 Meta 页）
 *
 * @retval 0=成功；-1=参数非法或 HAL 擦除失败
 * @note 擦一页约 20~40 ms，期间 CPU 停住；只能在主循环调用，
 *       绝不能在中断里调用。Boot 区永远不允许擦。
 *
 * 安全边界：Boot 区（0x08000000~0x08003FFF）永远不允许擦。
 */
int BootFlash_ErasePage(uint32_t addr);

/**
 * @brief 擦除并写入一页 App 数据。
 *
 * @param addr App 页首地址
 * @param data 数据
 * @param len  有效长度（<= 2 KB；不足部分保持 0xFF）
 *
 * @retval 0=成功；-1=参数非法、擦除失败或编程中途失败
 * @note 内部先擦整页再按半字编程，整页耗时 20~40 ms；
 *       只能在主循环调用，不能在中断里调用。
 *
 * 每页都是“先擦后写”；奇数长度最后补 0xFF。
 */
int BootFlash_WritePage(uint32_t addr, const uint8_t *data, uint16_t len);

/**
 * @brief 读取并校验 Meta。
 *
 * @param meta 输出
 *
 * @retval 0=合法；1=空白；2=损坏（meta 为 NULL 时也返回 1）
 * @note 只读 Flash（内存映射）并做 RAM 校验，无阻塞，任意上下文可调用；
 *       返回 1/2 时会把 *meta 清零。
 *
 * 空白通常表示“用户用 ST-Link 直接烧过 App，还没走过升级流程”，
 * 此时允许 Boot 用 App 向量是否合法来决定跳不跳。
 * 损坏则一律不跳，停在升级模式。
 */
int BootFlash_ReadMeta(BootMeta *meta);

/**
 * @brief 擦除 Meta 页并写入一份新 Meta。
 *
 * @param meta 待写内容；magic/version/check 会自动补齐
 *
 * @retval 0=成功；-1=擦除或编程失败
 * @note 先擦 Meta 页再按半字写 24 字节，耗时 20~40 ms；
 *       只能在主循环调用，不能在中断里调用。
 */
int BootFlash_WriteMeta(const BootMeta *meta);

/**
 * @brief 把 Meta 标记为 UPDATING。
 *
 * 在第一帧真正要写 App 的 DATA 之前调用。
 * 如果已经是 UPDATING，直接返回 0，避免重复擦 Meta 页。
 *
 * @param 无
 * @retval 0=成功（原本已是 UPDATING 也返回 0）；-1=写 Flash 失败
 * @note 幂等：已是 UPDATING 时不再擦 Meta 页。最坏情况耗时 20~40 ms，
 *       只能在主循环调用，不能在中断里调用。
 */
int BootFlash_InvalidateMeta(void);

#endif /* BOOT_FLASH_H */
