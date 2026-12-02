/*
 * key.h —— 按键抽象层公共定义
 *
 * 【文件作用】定义"一个按键"的通用数据结构、事件结构 job_t、按键路由方式和板级引脚宏。
 * 【所属层次】应用层输入模块（app/key），位于 GPIO 驱动与 UI 回调之间。
 * 【调用关系】各 KEY*.c 用 key_Handle 描述自己的按键；
 *             key.c 的 vkeyOneSca() 负责扫描/消抖/投递；
 *             keyTask.c 的消费者任务取出 job_t 并执行 ClickCallback。
 * 【数据流】GPIO 电平 → vkeyOneSca 检测下降沿 → job_t 入队（或给信号量）
 *           → KEYWORK/KEYSLOW 任务 → 面板回调（general/scale/cursor/Run_mode）。
 */
//任务写有结构体   ——》保存上次的状态   按钮按下需要发生的回调函数  检测按钮的回调 主要检测按钮的替换
#ifndef OSCILLOSCOPE_KEYS_KEY_H
#define OSCILLOSCOPE_KEYS_KEY_H
#include "main.h"
#include <stdint.h>
//决定用队列还是信号量
// 路由宏：决定按键事件走哪条通路
//   ROUTE_QUEUE=0：公共队列 xKeysQue，由 KEYWORK 任务处理（KEY1~KEY4）
//   ROUTE_SEM  =1：直接释放按键自带的二值信号量（当前工程未使用）
//   ROUTE_SLOW =2：慢回调队列 xSlowKeyQue，由 KEYSLOW 唯一任务串行处理（KEYU/KEYD）
#define ROUTE_QUEUE   0
#define ROUTE_SEM     1
#define ROUTE_SLOW    2   // 慢回调专用队列：KEYU/KEYD 这类会重配硬件、重算波表的键
/* InitkeyTyped 字段说明：
 *   keyReadPin    ：读引脚函数，返回 GPIO_PIN_SET(未按)/GPIO_PIN_RESET(按下)
 *   ClickCallback ：按下回调，在消费者任务里执行，禁止长时间阻塞
 *   arg           ：回调参数；本工程各键均传 NULL */
typedef struct{
     //检测按钮的回调 主要检测按钮的替换
    GPIO_PinState (*keyReadPin)(void);
    void (*ClickCallback)(void* arg);
    void* arg;//回调参数 这什么都有可能
} InitkeyTyped;//专门放回调的
/* key_Handle 字段说明（旧注释里的“记信号”应理解为“信号量”）：
 *   id     ：1~4=KEY1~KEY4，5/6=KEYU/KEYD，仅裸机打印用
 *   rounte ：路由方式（字段名沿用历史拼写 rounte，改名会波及所有按键初始化）
 *            ROUTE_QUEUE=0 公共队列 / ROUTE_SEM=1 二值信号量 / ROUTE_SLOW=2 慢队列
 *   pre    ：上次扫描电平，用于检测"松开→按下"边沿，由 vkeyOneSca 维护
 *   Init   ：读引脚函数与按下回调
 *   xSem   ：ROUTE_SEM 时使用的信号量，其它路由下为 NULL */
typedef struct{
    uint8_t id;    // 按键编号：1~4=KEY1~KEY4，5/6=KEYU/KEYD；裸机打印用
    uint8_t rounte;//路径  是记信号（几需要单独的任务不卡在队列的）  还是队列
    GPIO_PinState pre;
    InitkeyTyped Init;//存函数信息
    SemaphoreHandle_t xSem;
}key_Handle;




/**
 * @brief 扫描一个按键：检测下降沿，命中则把事件投递到对应通路。
 * @param key 待扫描的按键对象（含读引脚函数、回调、上次电平、路由方式）
 * @retval 无
 * @note  非阻塞：队列发送超时为 0，满则丢弃本次事件；
 *        在 BmCore 的 10ms 节拍或 KEYSCAN 任务中调用，不可在中断里调用。
 */
void vkeyOneSca(key_Handle* key);
/**
 * @brief 初始化按键的上次电平状态（默认视为松开/高电平）。
 * @param key 待初始化的按键对象
 * @retval 无
 * @note  必须在开始扫描前调用，否则第一次扫描可能误判为按下。
 */
void keyInit(key_Handle* key);



/* job_t 字段说明：
 *   id  ：按键编号（裸机宿主没有 UI 回调时用它区分按键）
 *   arg ：传给回调的参数
 *   xfu ：按下时要执行的回调；为 NULL 时消费者任务跳过 */
typedef void (*Vjob_fuc)(void* arg);
typedef struct{
    uint8_t id; // 按键编号；裸机宿主没有 UI 回调时用它区分按键
    void* arg;//函数的参数
    Vjob_fuc xfu;
}job_t;

#ifdef BM_BAREMETAL
uint8_t bmKeyPop(job_t *job); // 裸机宿主：从静态环形队列取一个按键事件
#endif
/* 公共按键队列（元素类型 job_t，深度 10），由 keyTask.c 创建并消费。 */
extern QueueHandle_t xKeysQue;//记得在负责所有键检测 需要为创建的队列给大小  别忘了
/* 慢回调专用队列：KEYU/KEYD 共用，由唯一的 KEYSLOW 任务按顺序执行，
 * 避免慢回调堵住公共队列，也避免两个任务并发操作同一批 UI 状态和 DAC/TIM5 */
extern QueueHandle_t xSlowKeyQue;
/* 按键硬件分布（全部内部上拉，按下为低电平）：
KEY1 -> PC9 -> IPU
KEY2 -> PA8 -> IPU
KEY3 -> PC15 ->IPU
KEY4 -> PC0 ->IPU
KEYU -> PC13 ->IPU
KEYD -> PC14 ->IPU*/
#define KEY1PORT GPIOC
#define  KEY1PIN GPIO_PIN_9

#define KEY2PORT GPIOA
#define KEY2PIN GPIO_PIN_8

#define KEY3PORT GPIOC
#define KEY3PIN GPIO_PIN_15


#define KEY4PORT GPIOC
#define KEY4PIN GPIO_PIN_0

/* 注意命名不统一（历史原因，勿改）：KEYU/KEYD 这两个宏本身就是端口，
 * 对应引脚宏叫 KEYUPIN/KEYPIN，而不是 KEYU_PIN/KEYD_PIN。 */
#define KEYU GPIOC
#define KEYUPIN GPIO_PIN_13

#define KEYD GPIOC
#define KEYPIN GPIO_PIN_14
#endif