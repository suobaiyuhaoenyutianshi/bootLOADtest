/**
 * @file    boot_port.h
 * @brief   传输层接口：把 UART/CAN 统一成“初始化、取一帧、发一帧”。
 *
 * 为什么要有这一层：
 *   Boot 的核心逻辑（序号、CRC、页擦写、Meta、跳转）不应该关心
 *   数据是从 USART1 来的还是从 CAN1 来的。
 *   boot_core.c 只调用 g_bootPort 的三个函数；
 *   两个构建目标各自链接一个 port_*.c，就得到 UART 版 / CAN 版。
 *
 * 约束：
 *   - Init() 在 BootLog_Init() 之后调用；
 *   - Poll() 必须非阻塞，没有帧就返回 0；
 *   - Send() 只在主循环上下文调用，不要在中断里调用；
 *   - 传输层只负责“帧的搬运”，不解析命令含义。
 *
 * 逻辑主线：
 *   main() 调 g_bootPort.Init()
 *   -> BootCore_Task() 调 g_bootPort.Poll() 取帧
 *   -> BootCore_SendAck() 调 g_bootPort.Send() 回 ACK。
 *   两个构建目标各链接一个 port_*.c，向上暴露同一个 BootPort 接口。
 */

#ifndef BOOT_PORT_H
#define BOOT_PORT_H

#include "boot.h"

typedef struct
{
    /**
     * @brief 初始化硬件并打开接收中断。
     *
     * UART：配置 NVIC，挂第一字节接收；
     * CAN ：配置 GPIO/位定时/过滤器/启动/FIFO0 中断。
     *
     * @param 无（通过 g_bootPort 隐式绑定具体实例）
     * @retval 无
     * @note 会配置外设/NVIC，只能在 main 初始化阶段调用；
     *       不能在中断里调用。
     */
    void (*Init)(void);

    /**
     * @brief 非阻塞取一帧。
     *
     * @param frame 输出帧
     *
     * @retval 1=取到一帧；0=暂时没有（当前实现不会返回 -1）
     * @note 这个函数会在主循环里被高频调用，绝不能阻塞等数据；
     *       可在主循环上下文安全调用，中断里不要调用（会改解析状态）。
     */
    int (*Poll)(BootFrame *frame);

    /**
     * @brief 发送一帧（ACK/NACK）。
     *
     * UART：编码成 AA55 帧后阻塞发送；
     * CAN ：拆成 8 字节 CAN 帧后投递到邮箱。
     *
     * @param frame 待发送的帧（当前只发 ACK）
     * @retval 无
     * @note UART 版内部 HAL_UART_Transmit 最长阻塞 1000 ms，CAN 版最多等
     *       10 ms 空邮箱；只能在主循环上下文调用，绝不能在中断里调用。
     */
    void (*Send)(const BootFrame *frame);
} BootPort;

/* 每个构建目标只定义一个 g_bootPort：
 *   boot_uart -> port_uart.c
 *   boot_can  -> port_can.c */
extern const BootPort g_bootPort;

#endif /* BOOT_PORT_H */
