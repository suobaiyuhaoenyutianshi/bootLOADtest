# 嵌入式状态机学习笔记

> 详细图文版（推荐阅读）：[embedded-state-machine.html](embedded-state-machine.html)
>
> 包含 10 章、5 张内联 SVG 状态图、23 个代码块，覆盖 switch-case、表驱动、函数指针、层次状态机与事件驱动。

## 本次变更记录（2026-12-02）

### 改前

- `docs/` 下没有专门讲状态机的笔记。
- 状态机逻辑分散在 Bootloader、UART 解析、C8T6 转发、按键扫描的源码与各自文档里，缺少一份把“状态图 → 迁移表 → 真实代码”串起来的材料。

### 改后

- 新增 `docs/EmbeddedStateMachine/embedded-state-machine.html`。
- 新增本 `README.md`，作为笔记索引与变更记录。
- 未修改任何 C 源码、CMake、链接脚本或硬件配置。

### 原因

- 把项目中已经存在的状态机实现集中成一份可复习、可面试复述、可现场排查的资料。
- 状态机是 Bootloader / OTA / 按键消抖的共同底层思路，单独成篇比散落在各文档里更容易建立整体认识。
- 笔记里的代码均取自当前工作区真实文件，并补充了“为什么这样设计”的说明。

## 内容目录

| 章节 | 内容 |
|---|---|
| 01 | 为什么需要状态机：标志位地狱、状态机的收益、何时不该用 |
| 02 | 五要素（状态/事件/守卫/动作/迁移）、Moore 与 Mealy |
| 03 | C 语言三种写法：switch-case、表驱动、函数指针，含完整代码与对比表 |
| 04 | Bootloader 顶层状态机：WAIT/RECV/DONE、序号/ACK、Meta 掉电保护、超时 |
| 05 | UART 逐字节解析状态机：8 状态链、CRC 校验、ISR 与主循环边界 |
| 06 | C8T6 转发状态机：7 状态、窗口、PING 回退、重试与超时 |
| 07 | 按键扫描：现有两状态隐式 FSM、四状态消抖 FSM、扫描节拍 |
| 08 | 进阶：层次状态机、Zephyr SMF、QP/C、FreeRTOS 事件队列、单元测试 |
| 09 | 设计检查清单与 8 个常见坑 |
| 10 | 面试问答、外部资料、项目代码索引 |

## 代码引用范围

- `bootloader/Src/boot_core.c`：顶层升级状态机、状态迁移表、超时处理。
- `bootloader/Src/port_uart.c`：8 状态逐字节解析器、CRC 校验、环形缓冲。
- `bootloader/Inc/boot.h`：帧格式、命令/状态码、超时与分区参数。
- `board_host/Inc/host.h`、`board_host/Src/host_core.c`：7 状态转发、窗口 ACK、PING 回退。
- `app/key/key.c`、`app/key/key.h`：现有按键边沿检测与 `pre` 状态字段。
- 笔记第 07 章的四状态消抖代码是**示例代码**，未替换项目源文件。

## 验证

- HTML 解析通过；统计结果为 10 个 `section`、5 个 SVG 状态图、23 个代码块。
- 本地 HTTP 预览验证：
  - Hero 标题与左侧目录正常显示；
  - 点击“实战二：UART 逐字节解析状态机”“实战四：按键扫描与消抖”可正确滚动到对应章节；
  - 无控制台报错，无页面级横向溢出；
  - 5 张状态图均正常渲染。
