# STM32F103 Bootloader：UART 版与 CAN 版

> 目标板：STM32F103RCT6（256 KB Flash / 48 KB RAM，页大小 2 KB）
> 代码分支：`bootloadtest`
> 参考：`C:\flushbonading\test427` 的 CAN 笔记、尚硅谷 Bootloader 课程代码、DeepSeek 分享链接（链接页面需要登录，实际以本地课程代码为准）
>
> **详细图文版（推荐阅读）**：[STM32F103 Bootloader 深入详解](stm32f103-bootloader-deep-dive.html)
> 包含配图、公式、代码逐段解释、CRC/ACK/重传/掉电保护/F103 差异/术语表。

---

## 0. 本次做了什么

1. 修掉 `#problems_and_diagnostics` 里的真实报错（`vKeyWOrksScan` 未定义）。
2. 新建分支 `bootloadtest`。
3. 写了两份可直接编译的 Bootloader：
   - UART 版：`bootloader/build/boot_uart.bin`（约 9.3 KB）
   - CAN 版：`bootloader/build/boot_can.bin`（约 9.8 KB）
   两版共用同一套 Flash 写入、协议、状态机和跳转代码，只有传输层不同。
4. 写了上位机 `bootloader/tools/iap_host.py`，UART/CAN 共用一套升级流程。
5. 写了 App 侧接入参考 `bootloader/app_side/`，并把 Boot/App 拆成两套独立链接配置：
   `bootloader/linker/STM32F103_BOOT.ld` 和 `app/linker/STM32F103_APP.ld`。
6. 生成 7 张图，见 `docs/Bootloader_UART_CAN/diagrams/`。

---

## 0.5 设计思路（代码为什么这样写）

这一节回答“为什么不是随便写个串口收数据、写 Flash”，也是读代码前最值得先看的部分。

### 0.5.1 三个独立镜像，不是一个大 bin

| 地址 | 内容 | 谁生成 | 谁烧 |
|---|---|---|---|
| `0x08000000` | Bootloader 16 KB | `bootloader/` 工程 | ST-Link 烧一次 |
| `0x08004000` | App 238 KB | 主工程换 App 链接脚本 | 首次 ST-Link，之后 UART/CAN |
| `0x0803F800` | Meta 2 KB | Bootloader 运行时写 | **不用手动烧** |

- Bootloader 必须固定在 `0x08000000`，负责擦写 App 区；
- App 必须能单独替换，所以链接到 `0x08004000`；
- Meta 只是升级记录，不是程序，烧录器不需要管它。

### 0.5.2 UART 版和 CAN 版为什么共核

```text
main.c
  ├─ port_uart.c  ─┐
  └─ port_can.c   ─┴─> boot_core.c ─> boot_flash.c
                           │
                           └─ boot_proto.c（CRC/帧编码/日志）
```

- `boot_core.c` 只处理 `BootFrame`，不知道数据从哪来；
- `boot_flash.c` 只有一份，掉电保护、页擦写不会出现“UART 对、CAN 错”；
- 两个 `port_*.c` 只做“收一帧/发一帧”，是唯一不同的地方。
- 因此：`boot_uart.bin` 和 `boot_can.bin` 是同一个程序的两种传输版本，**二选一**。

### 0.5.3 START 只放长度，END 才放 CRC

```text
START: app_len(4)
DATA : seq(2) + data
END  : app_crc32(4)
```

原因：CAN 一帧只有 8 字节，START 同时放长度和 CRC 装不下。
统一成“START=长度、END=CRC”后，UART 和 CAN 的状态机、上位机代码完全共用。
CRC32 放 END 还有一个好处：只有在所有数据都收完后才做最终校验，语义更自然。

### 0.5.4 为什么每 8 帧 ACK，而不是每帧 ACK

- 每帧 ACK：CAN/UART 上 ACK 流量太大，USB-CAN 适配器延迟会拖慢整个升级；
- 完全不 ACK：丢一帧后 Boot 还在等，上位机不知道，只能干等超时；
- 8 帧一个窗口：UART 是 8×256=2048 B（2 KB），CAN 是 8×5=40 B，兼顾吞吐和可控重传。

丢帧时：
1. Boot 的 `s_since_ack` 不到 8，不回 ACK；
2. 上位机超时后发 `PING`；
3. Boot 回 `ACK(next_seq)`；
4. 上位机从 `next_seq` 对应的 offset 回退重发。

ACK 窗口按“收到的帧数”计数，不按 `seq % 8`，这样重传后窗口不会错位。

### 0.5.5 Meta 为什么要有 UPDATING / VALID

| 状态 | 含义 | 上电行为 |
|---|---|---|
| 空白 | 没走过升级，可能用 ST-Link 直接烧过 App | App 向量合法就允许跳 |
| UPDATING | 正在写 App，App 可能不完整 | 停在 Boot，绝不跳 |
| VALID | 升级完成且 CRC/向量都通过 | 允许跳 App |
| 损坏 | Meta 内容对不上 check | 停在 Boot，等待重新升级 |

关键时序：**START 不立刻作废 Meta，第一帧真正要写 Flash 的 DATA 之前才写 UPDATING**。
这样“发了 START 又反悔/掉电”不会破坏旧 App；一旦开始写，掉电也不会跳半截程序。

### 0.5.6 为什么用 2 KB 页缓冲 + 懒擦除

F103 擦一页要 20~40 ms，写一页要按半字循环。如果每收到一帧就擦一次：
- 擦除次数爆炸；
- 中断被长时间推迟，UART/CAN 容易丢数据。

做法：
- 开一个 2 KB 的 `s_page_buf`；
- 数据先填缓冲，填满一页才 `BootFlash_WritePage()`（擦 + 写）；
- 最后一页不足 2 KB，END 时补 0xFF 再写。

这样每页只擦一次，且 RAM 只多 2 KB。

### 0.5.7 跳转前为什么要做一整套“交接”

`BootJump_ToApp()` 的顺序：

1. `__disable_irq()`：跳转过程中不能再进 Boot 的中断；
2. 清 NVIC 的 `ICER/ICPR`：防止 App 一开中断就进旧中断；
3. 停 SysTick：App 会按自己的时钟重新配置；
4. `HAL_DeInit()`：注销 HAL 内部状态；
5. `SCB->VTOR = 0x08004000`：中断向量切到 App；
6. `__set_MSP(App 初始栈顶)`；
7. `__DSB()/__ISB()` 后跳到 App 的 `Reset_Handler`。

少任何一步都可能出现“App 能跑但一进中断就死”或“栈还是 Boot 的栈”。

### 0.5.8 App 为什么必须链接到 0x08004000

- Bootloader 占 `0x08000000~0x08003FFF`；
- App 的 `.isr_vector` 必须放在 `0x08004000`，否则 Boot 的向量检查会拒绝；
- `.bin` 本身不带地址，**链接地址必须等于烧录地址**；
- `Debug` 预设默认链接在 `0x08000000`；要配合 Bootloader，用 `App16K` 预设（`app/linker/STM32F103_APP.ld`）。

### 0.5.9 代码阅读顺序

| 顺序 | 文件 | 重点看什么 |
|---|---|---|
| 1 | `Inc/boot.h` | Flash 分区、协议帧格式、命令/状态码 |
| 2 | `Src/main.c` | 时钟、日志、传输层初始化、主循环 |
| 3 | `Src/port_uart.c` / `port_can.c` | 一帧怎么收、怎么发、环形缓冲 |
| 4 | `Src/boot_core.c` | 状态机、序号/ACK、页缓冲、Meta、跳转 |
| 5 | `Src/boot_flash.c` | 页擦除、半字写入、UPDATING/VALID |
| 6 | `Src/boot_proto.c` | CRC16/CRC32、帧编码、日志 |
| 7 | `bootloader/tools/iap_host.py` | 上位机窗口、PING/重传、CRC 自检 |

### 0.5.10 关键参数速查

| 参数 | 值 | 原因 |
|---|---|---|
| Boot 区 | 16 KB | 两个版本实测 9.3/9.8 KB，留升级余量 |
| App 区 | 238 KB | 256 KB - 16 KB Boot - 2 KB Meta |
| 页大小 | 2 KB | F103RCT6 高密度 Flash |
| UART | 115200 8N1 | 稳定、USB-TTL 通用 |
| CAN | 500 kbps | 台架稳定；宏可改 1 Mbps |
| UART 数据/帧 | 256 B | 8 帧 = 2 KB，正好一页 |
| CAN 数据/帧 | 5 B | 8 B - CMD - 2 B seq |
| ACK 窗口 | 8 帧 | 兼顾吞吐和重传粒度 |
| 等待 START | 3 s | 给上位机/复位留时间 |
| 接收超时 | 5 s | 判断上位机断流 |

### 0.5.11 Bootloader 和 App 是两套 LD、两套配置

![两个工程两套 LD](diagrams/07_two_projects_two_ld.png)

| 配置 | 用的 LD | 链接地址 | 产物 | 烧到 |
|---|---|---|---|---|
| Bootloader | `bootloader/linker/STM32F103_BOOT.ld` | `0x08000000 / 16 KB` | `boot_uart.bin` / `boot_can.bin` | `0x08000000` |
| **App16K** | `app/linker/STM32F103_APP.ld` | `0x08004000 / 238 KB` | `app/build/App16K/app.bin` | `0x08004000` |
| Debug（可选） | `app/linker/STM32F103_DEBUG.ld` | `0x08000000 / 256 KB` | `app/build/Debug/app.bin` | `0x08000000`，不配合 Boot |

为什么不能共用一个 LD：

- 一个 LD 只能给“一个程序”分配地址；
- Boot 和 App 是两个独立的二进制，向量表不能叠在同一个地址；
- 如果 App 也用 `0x08000000`，它会把 Boot 覆盖掉，或者 Boot 的向量检查直接拒绝跳转。

三份 LD 的**实际差异只有 FLASH 一行**（忽略顶部注释）：

```ld
/* 原版：Debug 独立运行 */
FLASH (rx) : ORIGIN = 0x8000000, LENGTH = 256K

/* Bootloader：只占前 16K */
FLASH (rx) : ORIGIN = 0x8000000, LENGTH = 16K

/* App16K：从 0x08004000 开始，最后 2K 留给 Meta */
FLASH (rx) : ORIGIN = 0x8004000, LENGTH = 238K
```

RAM、`.isr_vector`、`.text`、`.data`、`.bss`、栈堆大小、TLS 段全部一样。
所以不是“把一份 LD 拆成两半”，而是两个程序各链接一次、各用一份 LD：

- `bootloader/CMakeLists.txt` → `-T bootloader/linker/STM32F103_BOOT.ld`
- `App16K` 预设 → `app/cmake/app16k-toolchain.cmake` → `-T app/linker/STM32F103_APP.ld`
- `Debug` 预设 → `-T app/linker/STM32F103_DEBUG.ld`（不配合 Boot）

怎么选：

```powershell
cd app

# 配合 Bootloader 的 App：链接到 0x08004000
cmake --preset App16K
cmake --build --preset App16K

# 不用 Bootloader，直接调试/独立运行：链接到 0x08000000
cmake --preset Debug
cmake --build --preset Debug

cd ..
```

对应关系：

- Boot 的 `BOOT_APP_BASE` = `0x08004000`；
- App16K 的 LD `ORIGIN` = `0x08004000`；
- 烧录 App 时地址填 `0x08004000`。

Keil 里就是两个工程、两个 IROM1：
Boot 工程 `0x08000000/0x4000`，App 工程 `0x08004000/0x3B800`。

### 0.5.12 bin 里的地址是谁写的

![编译链接流程](diagrams/08_build_flow.png)

不是 C 代码写的，也不是 bin 自己生成的，流程是：

1. `gcc -c` 把 `.c` 编译成 `.o`，这时地址还是占位/相对的；
2. 链接器 `ld` 按 LD 的 `MEMORY` 给每个段分配绝对地址：
   `.isr_vector` 放到 `ORIGIN`，`.text/.rodata/.data/.bss` 依次排；
3. 生成 ELF，里面已经是绝对地址；
4. `objcopy -O binary` 把 ELF 的字节抽成 `.bin`；
5. `.bin` **没有地址头**，字节 0 写到哪里，由烧录器/Bootloader 决定。

本工程实际的 bin 头 8 字节：

| 文件 | 前 8 字节 | 含义 |
|---|---|---|
| `boot_uart.bin` | `00 C0 00 20 0D 0E 00 08` | SP=`0x2000C000`，Reset=`0x08000E0D` |
| `app/build/App16K/app.bin` | `00 C0 00 20 59 DD 00 08` | SP=`0x2000C000`，Reset=`0x0800DD59` |

这两个 Reset 地址是链接器按 LD 生成的，不是你手写的。
把 LD 的 `ORIGIN` 改掉，这两个地址就会跟着变。

所以三个地址必须一致：

```text
LD 的 ORIGIN  =  烧录器填的地址  =  Boot 里的 BOOT_APP_BASE
```

- Boot：LD `0x08000000`，烧到 `0x08000000`；
- App16K：LD `0x08004000`，烧到 `0x08004000`，Boot 的 `BOOT_APP_BASE` 也是 `0x08004000`。

`.hex` 文件自带地址记录，烧录器会自动按记录写；
`.bin` 不带地址，必须自己填起始地址，这就是为什么 `.bin` 容易搞混。

### 0.5.13 官方资料怎么说

- **GNU ld 官方文档**：`MEMORY` 命令描述目标内存块的位置和大小，
  `ORIGIN` 是起始地址，`LENGTH` 是长度。链接器按这个把段放进去。
  [MEMORY (LD)](https://sourceware.org/binutils/docs/ld/MEMORY.html)

- **ST AN3965（IAP）**：用户程序要用“工具链接器文件”把加载地址设为
  `0x08004000`，并设置中断向量表。说明“改 LD 地址”是 ST 官方要求的做法。
  [AN3965](https://www.st.com/resource/en/application_note/an3965-stm32f40xstm32f41x-inapplication-programming-using-the-usart-stmicroelectronics.pdf)

- **ST AN2557（STM32F10x IAP）**：Bootloader + 用户 App 的 IAP 流程，
  App 从定义好的用户地址开始。
  [AN2557](https://www.st.com/resource/en/application_note/cd00161640-stm32f10x-in-application-programming-using-the-usart-stmicroelectronics.pdf)

- **ST 社区实例**：Bootloader 放 `0x08000000`，App 的 LD 改成
  `FLASH (rx) : ORIGIN = 0x08004000`。
  [bootloader with 2 application](https://community.st.com/stm32-mcus-products-25/bootloader-with-2-application-161276)

- **ST Wiki / CubeIDE**：`.ld` 是 CubeMX/CubeIDE 自动生成的链接脚本，
  里面有 `MEMORY { RAM..., FLASH... }`，不是从芯片里“下载”的。
  [ST Wiki: linker script MEMORY](https://wiki.st.com/stm32mcu/wiki/InternalMemory:How_to_execute_functions,_interrupts_and_code_in_internal_SRAM_with_STM32CubeIDE)

- **Keil**：Bootloader 和 App 用两个工程，各自的 IROM1 起始地址不同；
  ST 社区示例：Bootloader IROM1 `0x08000000`，App IROM1 `0x08010000`。
  [ST 社区: IAP application startup error](https://community.st.com/t5/stm32-mcus-products/iap-application-startup-error/m-p/524034)

结论：

- LD 是**工程里的链接器配置文件**，不是从芯片读出来的；
- CubeMX 最初按芯片型号生成一份；为了 Bootloader，**必须**复制/修改成两份；
- Boot 和 App 是两个独立程序、两个独立 LD、两个独立 bin，分别烧到各自地址。

### 0.5.14 一个仓库里两个项目，链接到底怎么发生

![官方 LD 拆成两份](diagrams/09_ld_split_steps.png)

仓库只是放代码的容器，不是“一次链接”。实际发生的是两次独立链接：

```text
① Bootloader
   gcc ... -T bootloader/linker/STM32F103_BOOT.ld ... -o boot_uart
   objcopy -> boot_uart.bin

② App16K
   gcc ... -T app/linker/STM32F103_APP.ld ... -o FreertosGUILab.elf
   objcopy -> app.bin
```

关键：

- **没有哪一次链接同时用两份 LD**；
- Boot 的链接命令里只有 `STM32F103_BOOT.ld`；
- App 的链接命令里只有 `STM32F103_APP.ld`；
- 两个 bin 各自烧到各自地址，不会合并。

修改清单（地址相关的只有这些）：

| 文件 | 改什么 | 现在改成 |
|---|---|---|
| `bootloader/CMakeLists.txt` | `-T` 指向哪份 LD | `bootloader/linker/STM32F103_BOOT.ld` |
| `app/cmake/app16k-toolchain.cmake` | `-T` 指向哪份 LD | `app/linker/STM32F103_APP.ld` |
| `bootloader/linker/STM32F103_BOOT.ld` | `FLASH LENGTH` | `16K` |
| `app/linker/STM32F103_APP.ld` | `FLASH ORIGIN / LENGTH` | `0x08004000 / 238K` |

C 源码不需要为了“地址”改动。
`BootApp_Init()`（VTOR）和 `BootApp_RequestUpgrade()`（BKP）是 App 侧的可选配合，
不是改地址本身；Boot 跳转时已经会设 VTOR。

### 0.5.15 一次编译、两次烧录、调试哪部分

#### 编译：不是一次出两个 bin

```text
Bootloader 工程  -> bootloader/build/boot_uart.bin 或 boot_can.bin
App16K 工程     -> app/build/App16K/app.bin
```

这是两个独立构建，各自生成一个 bin。
`Debug` 是同一个 App 源码的另一种构建，生成 `app/build/Debug/app.bin`（0x08000000，独立运行）。
所以不是“两个 App”，是**同一个 App 的两种链接配置** + **一个独立的 Bootloader**。

#### 烧录：两次写，两个区域

| 区域 | 地址 | 写什么 | 什么时候写 |
|---|---|---|---|
| Boot | `0x08000000 ~ 0x08003FFF` | `boot_uart.bin` / `boot_can.bin` | 第一次用 ST-Link，之后不再动 |
| App | `0x08004000 ~ 0x0803F7FF` | `app16k.bin` | 第一次 ST-Link，之后 OTA |
| Meta | `0x0803F800 ~ 0x0803FFFF` | 无 | Boot 升级成功后自己写 |

- 写 App **不会**动 Boot：只要烧录工具不勾 `Full chip erase`，它只擦写 App 覆盖到的页。
- OTA 更明确：Boot 只擦/写 App 区的页，Boot 自己和 Meta（直到最后）都不动。
- 写 Flash 是**按页**的：Boot 每收满 2 KB 写一页，不是一次性擦整片。
- Meta 不是程序，不用手动烧。

#### 调试：你调的是哪个 ELF，就调哪部分

| 想调什么 | 用哪个构建 | 下载/链接地址 | 会不会覆盖 Boot |
|---|---|---|---|
| Bootloader 逻辑 | `bootloader` 工程 | `0x08000000` | 写的就是 Boot 本身 |
| Boot 后面的 App | `App16K` 预设 | `0x08004000` | 不会，Boot 保留 |
| 独立 App（不经过 Boot） | `Debug` 预设 | `0x08000000` | **会覆盖 Boot** |

- 调 App16K：调试器把 App ELF 写到 `0x08004000`，Boot 留在 `0x08000000`；
  可以调试器直接把 PC 指到 App 的 Reset_Handler，也可以复位让 Boot 跳过去。
- 调 Boot：调试器把 Boot ELF 写到 `0x08000000`，断点只在 Boot 代码里。
- **不要用 `Debug` 预设去调“Boot 后面的 App”**：它链接在 `0x08000000`，下载会覆盖 Boot。
- 想“从 Boot 单步进 App”需要同时加载两份符号，属于联调；一般分开调更简单。

## 0.6 项目文件架构（谁是谁）

![项目架构](diagrams/10_project_structure.png)

最外层是 **Git 仓库**，里面是两个**兄弟工程**（已按推荐结构迁移）：

1. **App 工程**：`app/CMakeLists.txt` + `app/CMakePresets.json`；
2. **Bootloader 工程**：`bootloader/CMakeLists.txt`。

`FreeRTOS`、UI、`Core` 都属于 `app/`；HAL/CMSIS/启动文件在 `shared/`；
Bootloader 不用 FreeRTOS，也不用 UI。
`App16K` 是 app 工程的一个构建预设，输出目录是 `app/build/App16K/`。

```text
FreertosGUILab/                 Git 仓库根（容器）
├─ app/                         App 工程（独立 CMake 工程）
│  ├─ CMakeLists.txt            App 顶层
│  ├─ CMakePresets.json         Debug / App16K 预设
│  ├─ user_sources.cmake        App 源文件收集
│  ├─ cmake/
│  │  ├─ gcc-arm-none-eabi.cmake Debug 工具链
│  │  ├─ app16k-toolchain.cmake  App16K 工具链
│  │  └─ stm32cubemx/CMakeLists.txt App 的 HAL/启动文件
│  ├─ linker/
│  │  ├─ STM32F103_APP.ld       App  0x08004000 / 238K
│  │  └─ STM32F103_DEBUG.ld     Debug 0x08000000 / 256K
│  ├─ build/                    App16K / Debug 生成物
│  ├─ Core/                     App 源码（main / MSP / 系统）
│  ├─ freeRTOS/                 App 用的 FreeRTOS
│  ├─ DmmAndGui/ LCD/ key/      App 业务/UI/按键
│  ├─ DRivers/                  App 的 lcd.a 等
│  └─ FreertosGUILab.ioc        App 的 CubeMX 工程
├─ bootloader/                  Bootloader 工程（独立 CMake 工程）
│  ├─ CMakeLists.txt            Boot 顶层
│  ├─ CMakePresets.json         MinSizeRel 预设
│  ├─ cmake/arm-none-eabi.cmake Boot 工具链
│  ├─ linker/STM32F103_BOOT.ld  Boot 0x08000000 / 16K
│  ├─ tools/iap_host.py         UART/CAN 上位机
│  ├─ build/                    Boot 生成物
│  ├─ Inc/ Src/                 Boot 源码
│  └─ app_side/                 App 侧参考代码（不编进 Boot）
├─ shared/                      Boot 和 App 共用源码
│  ├─ third_party/stm32cube_f1/ HAL/CMSIS（两边各自编译一份）
│  ├─ startup_stm32f103xe.s
│  └─ system_stm32f1xx.c
├─ docs/                        笔记、图
│  └─ FreertosGUILab_LINKER/    拖桌面的对照副本，不参与构建
└─ legacy/                      旧链接脚本/旧工具链，保留兼容
```

### 各 CMake/配置文件干什么

| 文件 | 属于谁 | 作用 |
|---|---|---|
| `app/CMakeLists.txt` | App | 定义 App 目标，引入 `user_sources.cmake` 和 `cmake/stm32cubemx` |
| `app/user_sources.cmake` | App | 收集 `freeRTOS/Src`、`key`、`LCD`、`DmmAndGui`、`Core/Src` 等源文件 |
| `app/cmake/stm32cubemx/CMakeLists.txt` | App | App 用的 HAL/启动文件 |
| `app/CMakePresets.json` | App | 选择 `Debug` / `App16K` / `Baremetal` |
| `app/cmake/gcc-arm-none-eabi.cmake` | App | `Debug` 的编译器参数 + `-T app/linker/STM32F103_DEBUG.ld` |
| `app/cmake/app16k-toolchain.cmake` | App | `App16K` 的编译器参数 + `-T app/linker/STM32F103_APP.ld` |
| `app/linker/STM32F103_DEBUG.ld` | App Debug | `FLASH ORIGIN=0x08000000 / 256K` |
| `bootloader/CMakeLists.txt` | Boot | 定义 Boot 目标，只编 Boot Src + HAL，不含 FreeRTOS/UI |
| `bootloader/CMakePresets.json` | Boot | `MinSizeRel` 预设，构建到 `bootloader/build/` |
| `bootloader/cmake/arm-none-eabi.cmake` | Boot | Boot 的编译器参数 |
| `bootloader/linker/STM32F103_BOOT.ld` | Boot | `FLASH ORIGIN=0x08000000 / 16K` |
| `app/linker/STM32F103_APP.ld` | App16K | `FLASH ORIGIN=0x08004000 / 238K` |
| `bootloader/tools/iap_host.py` | Boot | UART/CAN 上位机 |

### 三句话记法

1. **仓库是容器**，里面是 `app/` 和 `bootloader/` 两个兄弟工程。
2. **FreeRTOS/UI 属于 `app/`**，Bootloader 不用它们。
3. **`App16K` 是 app 工程的构建预设**，不是源码目录；输出在 `app/build/App16K/`。

## 0.7 仓库结构：别人怎么做 / 我的建议

![现在 vs 推荐](diagrams/11_repo_layout_compare.png)

查到的实际做法：

1. **Hodea STM32F0 工程模板**：一个仓库，`boot/`（Bootloader）、`appl/`（App）、`share/`（共用代码），
   Boot 和 App 独立构建。这是和我们最接近的做法。
   [Hodea 模板](https://hodea.github.io/hodea-stm32f0-project-template/)

2. **ST 官方 X-CUBE-IAP-USART**：一个软件包里放 `IAP_Main`（Bootloader）和
   `IAP_Binary`（Application）两个子工程，各自有工程文件。
   [ST IAP 文档](https://www.st.com/content/ccc/resource/technical/document/application_note/27/38/37/58/c2/8c/40/07/DM00161366.pdf/files/DM00161366.pdf/jcr:content/translations/en.DM00161366.pdf)

3. **Renesas / MCUboot 的 Git 结构建议**：Bootloader、Application 作为
   **兄弟目录**放在同一个父目录，Git 初始化在父目录；不要把项目嵌套在另一个项目里。
   [Renesas: MCUboot multi-project Git structure](https://community.renesas.com/mcu/ra/f/forum/58960/mcuboot-multi-project-workspace-git-structure-and-versioning-guidelines)

4. **STM32CubeIDE**：一个 workspace 可以放多个项目，但项目本身仍是独立的；
   workspace 只是协调工具，不会把两个项目合并。
   [STM32CubeIDE VS Code: Multi-project workspaces](https://dev.st.com/stm32cube-docs/stm32cubeide-vscode/latest/en/docs/markup/workspace_and_extension_workflow/multi_project_workspaces.html)

5. **两个独立仓库**：适合 Bootloader 作为通用产品、多个 App 复用，或不同团队维护；
   单个产品用它会增加版本同步、CI、共享代码管理成本。

### 迁移后的结构

```text
FreertosGUILab/
├─ app/           App 工程：CMake + linker + build
├─ bootloader/    Boot 工程：CMake + linker + tools + build
├─ shared/        HAL/CMSIS/startup/system
├─ docs/          笔记、图、桌面副本
└─ legacy/        旧链接脚本/旧工具链
```

**现在已经按这个结构迁移完成**：`app/` + `bootloader/` + `shared/`。
迁移后已验证三个构建：

- `Debug`：`0x08000000`，100512 B；
- `App16K`：`0x08004000`，100512 B；
- Bootloader：`0x08000000`，9244/9820 B。

目录迁移和功能改动是分开做的，每一步都重新编译过。

### Git 会不会管理二进制？

不会。`.gitignore` 已经忽略：

```text
build/
*.bin
*.hex
*.elf
*.map
compile_commands.json
```

`git check-ignore` 确认：

- `app/build/App16K/app.bin` → 被 `build/` 忽略；
- `bootloader/build/boot_uart.bin` → 被 `build/` 忽略；
- `docs/FreertosGUILab_LINKER/output/*.bin` → 被 `*.bin` 忽略。

所以一个仓库放两个项目，**不会让 Git 管理固件二进制**。Git 只跟踪源码、LD、CMake、文档。

### 后续

1. 现在目录已经重构完，Boot 和 App16K 两套构建都通过；
2. 先做功能验证：烧录、跳转、OTA；
3. 如果以后 Bootloader 要给多个产品复用，再考虑拆成两个仓库。

---

## 1. 为什么 Problems 面板报错

### 1.1 真实错误只有一条

[main.c](file:///c:/Users/zhouhaoen/OneDrive/Desktop/FreertosGUILab/app/Core/Src/main.c#L289) 第 289 行调用了：

```c
xTaskCreate(vKeyWOrksScan, ...);
```

但工程里根本没有 `vKeyWOrksScan` 这个函数。实际的按键扫描函数是
[keyTask.c](file:///c:/Users/zhouhaoen/OneDrive/Desktop/FreertosGUILab/app/key/keyTask.c#L71-L78) 里的 `vKeyScanStep()`，
它原本由 BmCore 的 10 ms 节拍调用；把主工程切回 FreeRTOS 宿主后，少了这个任务包装。

另外还漏了 `VkeyTotalInit(NULL)`：`xKeysQue` 没创建，就算编译过了，
`xQueueSend(NULL, ...)` 也会在运行时触发 `configASSERT`。

### 1.2 修复内容

- [keyTask.h](file:///c:/Users/zhouhaoen/OneDrive/Desktop/FreertosGUILab/app/key/keyTask.h#L8-L11) 增加 `vKeyScanTask()` 声明。
- [keyTask.c](file:///c:/Users/zhouhaoen/OneDrive/Desktop/FreertosGUILab/app/key/keyTask.c#L82-L88) 新增任务函数：

```c
void vKeyScanTask(void *pvArg){
    (void)pvArg;
    for(;;){
        vKeyScanStep();
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
```

- [main.c](file:///c:/Users/zhouhaoen/OneDrive/Desktop/FreertosGUILab/app/Core/Src/main.c#L283-L290)：
  - `vDMMInit()` 后调用 `VkeyTotalInit(NULL);`，创建 `xKeysQue` 并初始化 6 个按键。
  - `xTaskCreate(vKeyScanTask, ...)`。

### 1.3 key.c 第 16 行不是错误

[key.c](file:///c:/Users/zhouhaoen/OneDrive/Desktop/FreertosGUILab/app/key/key.c#L13-L18) 的：

```c
#ifdef BM_BAREMETAL
static job_t s_bmKeyQ[BM_KEYQ_LEN];
```

只在 Baremetal 预设下参与编译。Debug 构建里它是灰显的“非活动代码”，不是错误。
之前根目录的 `compile_commands.json` 还是 `build/Baremetal` 生成的（带 `-DBM_BAREMETAL=1`），
和当前 Debug 代码不一致，编辑器容易看起来“很红”。

### 1.4 验证结果

- `cmake --build app/build/Debug` 成功：FLASH 100512 B / 256 KB，RAM 44624 B / 48 KB。
- 根目录 `compile_commands.json` 已刷新为 Debug 配置（61 个条目，`-DDEBUG`，没有 `BM_BAREMETAL`）。
- `clangd --check Core/Src/main.c`：0 条源码诊断（日志里的 4 条是 clangd 内部 tweak 失败，不是代码错误）。
- `bootloader/compile_commands.json` 已生成，Bootloader 源码单独索引，`clangd --check boot_core.c` 0 error。

> 如果 IDE 还显示旧波浪线：命令面板执行 `clangd: Restart language server`，
> 或关闭文件重新打开。先确认根目录 `compile_commands.json` 的 `command` 里没有 `BM_BAREMETAL`。

---

## 2. Flash 分区

![Flash 分区](diagrams/01_flash_map.png)

| 区域 | 地址 | 大小 | 说明 |
|---|---|---|---|
| Bootloader | `0x08000000` ~ `0x08003FFF` | 16 KB | UART 版 / CAN 版二选一，烧到同一个地址 |
| App | `0x08004000` ~ `0x0803F7FF` | 238 KB | App 必须链接到 `0x08004000` |
| Meta | `0x0803F800` ~ `0x0803FFFF` | 2 KB | 升级元数据 |

Meta 结构（24 字节）：

```c
typedef struct {
    uint32_t magic;     // "BOOT"
    uint32_t version;
    uint32_t state;     // 0=UPDATING, 1=VALID
    uint32_t app_len;
    uint32_t app_crc;
    uint32_t check;     // 前面 5 个字段异或 0xA5A5A5A5
} BootMeta;
```

- `state=UPDATING`：升级进行中。掉电后 Bootloader 不会跳 App。
- `state=VALID`：升级完成且 CRC、App 向量都校验通过。
- Meta 整页空白 + App 向量合法：认为是 ST-Link 直接烧录的 App，3 秒后跳转。

---

## 3. 启动流程

![启动流程](diagrams/02_boot_flow.png)

```text
上电
  │
  ├─ 读 Meta + 检查 App 向量
  │     ├─ Meta=UPDATING 或 App 向量不合法 → 停在升级模式，等 START
  │     └─ Meta=VALID / 空白 + App 向量合法
  │           ├─ BKP_DR1 == 0xB007（App 请求升级）→ 停在升级模式
  │           └─ 否则等 START 3 秒，超时跳 App
  │
  └─ 收到 START → 收 DATA → 按 2 KB 页写 Flash → END 校验 → 写 Meta VALID → 跳 App
```

关键设计：

1. **START 不立刻作废 Meta**。只有第一帧真正要写 Flash 前才把 Meta 标成 `UPDATING`。
   - START 后直接掉电 / ABORT：旧 App 完整，仍可跳旧 App。
   - 一旦开始写 App：Meta 已经是 `UPDATING`，掉电绝不会跳半截程序。
2. **写完 App 先检查新 App 向量，再写 VALID**。防止把链接在 `0x08000000` 的 App 误当成可跳转固件。
3. **BKP_DR1** 是 App → Boot 的“请求升级”信箱，16 位魔术字 `0xB007`。

---

## 4. UART 版

![UART 链路](diagrams/05_link_topology.png)

### 4.1 硬件与参数

| 项目 | 值 |
|---|---|
| 外设 | USART1 |
| 引脚 | PA9 = TX，PA10 = RX |
| 波特率 | 115200，8N1，无流控 |
| 上位机 | USB-TTL（3.3 V），共地 |
| 每帧数据 | 最多 256 字节 |
| ACK 窗口 | 每 8 帧回一次（UART 2 KB，CAN 40 B） |

### 4.2 帧格式

![UART 帧](diagrams/03_uart_frame.png)

```text
AA 55 | CMD | LEN_L LEN_H | PAYLOAD ... | CRC16_L CRC16_H
```

- `CRC16`：CCITT-FALSE，poly `0x1021`，init `0xFFFF`，覆盖 `CMD + LEN + PAYLOAD`。
- 命令语义（与 CAN 版完全一致）：
  - `START`：payload = `app_len(4, LE)`
  - `DATA`：payload = `seq(2, LE)` + 数据
  - `END`：payload = `app_crc32(4, LE)`
  - `ABORT` / `PING`
  - `ACK`：payload = `status(1)` + `next_seq(2, LE)`

### 4.3 代码入口

| 文件 | 作用 |
|---|---|
| [port_uart.c](file:///c:/Users/zhouhaoen/OneDrive/Desktop/FreertosGUILab/bootloader/Src/port_uart.c) | 4 KB 环形缓冲、逐字节中断接收、AA55 帧解析、发送 |
| [boot_core.c](file:///c:/Users/zhouhaoen/OneDrive/Desktop/FreertosGUILab/bootloader/Src/boot_core.c) | 状态机、序号/ACK、CRC、写 Flash、跳转 |
| [boot_flash.c](file:///c:/Users/zhouhaoen/OneDrive/Desktop/FreertosGUILab/bootloader/Src/boot_flash.c) | 2 KB 页擦除、半字写入、Meta 读写 |
| [boot_proto.c](file:///c:/Users/zhouhaoen/OneDrive/Desktop/FreertosGUILab/bootloader/Src/boot_proto.c) | CRC16/CRC32、帧编码、UART 日志 |

> UART 版与升级数据共用 USART1 打日志。日志是 ASCII，不会出现 `0xAA 0x55`，
> 上位机解析器会自动跳过；不要在中断里打日志。

---

## 5. CAN 版

![CAN 链路](diagrams/05_link_topology.png)

### 5.1 硬件与参数

| 项目 | 值 |
|---|---|
| 外设 | CAN1（bxCAN） |
| 引脚 | PA11 = CAN_RX，PA12 = CAN_TX |
| 收发器 | 外接 SN65HVD230（3.3 V）或带电平转换的 TJA1050 |
| 波特率 | 500 kbps（宏可改 1000 kbps） |
| 终端电阻 | 总线物理两端各 120 Ω，断电测 H/L 约 60 Ω |
| 接线 | H-H、L-L、共地；至少两个节点才能 ACK |
| 报文 ID | PC→MCU `0x7E0`，MCU→PC `0x7E1`，标准帧 |
| 过滤器 | bank 0，32 位掩码，精确匹配 `0x7E0` |

位定时（APB1 = 36 MHz）：

| 波特率 | Prescaler | BS1 | BS2 | 验算 |
|---|---|---|---|---|
| 500 kbps | 9 | 5 TQ | 2 TQ | 36 / 9 / (1+5+2) = 0.5 Mbps |
| 1 Mbps | 4 | 5 TQ | 3 TQ | 36 / 4 / (1+5+3) = 1 Mbps |

### 5.2 CAN 帧怎么装

经典 CAN 一帧只有 8 字节，所以每帧牺牲 1 字节放 16 位序号：

![CAN DATA 帧](diagrams/06_can_frame.png)

```text
DATA : byte0=0x02, byte1..2=seq(LE), byte3..7=5 字节固件数据
START: byte0=0x01, byte2..5=app_len(LE)
END  : byte0=0x03, byte2..5=app_crc32(LE)
ACK  : byte0=0x81, byte1=status, byte2..3=next_seq(LE)
```

为什么序号用 2 字节：

- UART 版 `seq` 是 16 位；CAN 版如果只用 8 位，238 KB / 5 B ≈ 4.8 万帧，
  8 位序号会回绕，两边的“期望序号”比较会错。
- 用 2 字节序号后，UART/CAN 可以共用同一个 `uint16_t s_next_seq` 状态机。

### 5.3 分段、ACK 与重传

![CAN 时序](diagrams/04_can_sequence.png)

- 上位机每 8 帧一个窗口，发完等 ACK。
- Bootloader 每收到 8 帧回一次 ACK，携带 `next_seq`。
- 丢帧时 Bootloader 的 `next_seq` 会停住；上位机超时后发 `PING`，
  Bootloader 回 `ACK(next_seq)`，上位机从该序号重传。
- `END` 到达后：
  1. 长度必须等于 START 的长度；
  2. 整包 CRC32 必须等于 END 里的 CRC；
  3. 新 App 的栈顶/复位向量必须合法；
  4. 全部通过才写 `Meta=VALID`，再 ACK、跳转。

### 5.4 代码入口

| 文件 | 作用 |
|---|---|
| [port_can.c](file:///c:/Users/zhouhaoen/OneDrive/Desktop/FreertosGUILab/bootloader/Src/port_can.c) | CAN1 500 kbps、过滤器、FIFO0 中断、8 字节帧拆装 |
| [boot_core.c](file:///c:/Users/zhouhaoen/OneDrive/Desktop/FreertosGUILab/bootloader/Src/boot_core.c) | 与 UART 版完全相同 |
| [boot_flash.c](file:///c:/Users/zhouhaoen/OneDrive/Desktop/FreertosGUILab/bootloader/Src/boot_flash.c) | 与 UART 版完全相同 |

---

## 6. UART 与 CAN 到底有什么不同

| 维度 | UART 版 | CAN 版 |
|---|---|---|
| 物理层 | 2 根线 TX/RX，点对点 | 差分 CANH/CANL，总线多节点 |
| 外部器件 | USB-TTL 即可 | 必须外接收发器 + 120 Ω 终端 |
| 帧长度 | 变长，单帧最多 256 B 数据 | 固定 8 B，单帧最多 5 B 数据 |
| 协议开销 | 7 字节帧头尾 / 256 B 数据 ≈ 2.7% | 3 字节头 / 5 B 数据 ≈ 60% |
| 吞吐 | 115200 约 11.5 KB/s；238 KB 约 21 s | 500 kbps 理论约 62 KB/s，实际 238 KB 约 15~25 s（受 Flash 擦写和 ACK 限制） |
| 寻址 | 无，靠端口 | 11 位 ID 仲裁，天然多设备 |
| 错误检测 | 帧 CRC16 + 整包 CRC32 | CAN 硬件 CRC/ACK/位填充 + 帧 CRC16 + 整包 CRC32 |
| 断线检测 | 靠接收超时（5 s） | 靠 ACK 超时、错误计数、Bus-Off |
| 单板调试 | USB-TTL 直接连 | 需要第二个 CAN 节点或回环模式；单节点无法 ACK |
| 代码复用 | 共用 `boot_core.c` / `boot_flash.c` / `boot_proto.c` | 同上，只换 `port_can.c` |
| 适用场景 | 调试口、维护口、低成本 | 车载/多板总线、远程节点、需要 ID 路由 |

一句话：

- **UART 简单、帧大、吞吐高，但只能点对点。**
- **CAN 抗干扰、可多节点、有硬件仲裁/错误管理，但每帧只有 8 字节，必须做分段、序号和 ACK/重传。**

---

## 7. F103 Flash 与跳转细节

### 7.1 页擦除 + 半字写入

F103RCT6 是高密度器件，**页大小 2 KB**。HAL 写 Flash 的顺序：

```c
HAL_FLASH_Unlock();

FLASH_EraseInitTypeDef erase = {0};
erase.TypeErase = FLASH_TYPEERASE_PAGES;
erase.Banks = FLASH_BANK_1;
erase.PageAddress = page_addr;   // 2 KB 对齐
erase.NbPages = 1;
HAL_FLASHEx_Erase(&erase, &page_error);

HAL_FLASH_Program(FLASH_TYPEPROGRAM_HALFWORD, addr, halfword);
HAL_FLASH_Lock();
```

几个容易踩的点：

- 只能按 **半字（16 位）** 写；奇数长度要补 `0xFF`。
- 写之前必须先擦除；擦除后是 `0xFF`。
- 擦一页约 20~40 ms，期间 CPU 会停，CAN/UART 中断可能被推迟；
  所以接收环形缓冲要足够大（UART 用了 4 KB，CAN 用了 8 帧）。
- 不要给 Boot 区开写保护（WRP），否则擦除会失败。
- 读保护（RDP）会导致 SWD 读不出 Flash，调试时先确认没开。

### 7.2 跳转 App 的四个条件

```c
SP  = *(uint32_t*)0x08004000;      // 必须在 0x20000000 ~ 0x2000C000，4 字节对齐
PC  = *(uint32_t*)0x08004004;      // 必须在 App 区，且 bit0 = 1（Thumb）
SCB->VTOR = 0x08004000;            // 中断向量表搬到 App
__set_MSP(SP);                     // 重设栈顶
((void(*)(void))PC)();             // 跳复位入口
```

跳之前做了：

- `__disable_irq()`
- 清 NVIC 的 `ICER/ICPR`
- 停 SysTick
- `HAL_DeInit()`

代码见 [boot_core.c](file:///c:/Users/zhouhaoen/OneDrive/Desktop/FreertosGUILab/bootloader/Src/boot_core.c#L372-L401)。

---

## 8. App 侧怎么接入

### 8.1 改链接地址

App 必须从 `0x08004000` 开始。现在已经拆成独立配置，不需要手动覆盖 LD：

- 链接脚本：[app/linker/STM32F103_APP.ld](file:///c:/Users/zhouhaoen/OneDrive/Desktop/FreertosGUILab/app/linker/STM32F103_APP.ld)
- 工具链：[cmake/app16k-toolchain.cmake](file:///c:/Users/zhouhaoen/OneDrive/Desktop/FreertosGUILab/app/cmake/app16k-toolchain.cmake)
- 预设：[CMakePresets.json](file:///c:/Users/zhouhaoen/OneDrive/Desktop/FreertosGUILab/app/CMakePresets.json) 里的 `App16K`

关键一行：

```ld
FLASH (rx) : ORIGIN = 0x8004000, LENGTH = 238K
```

用法：

```powershell
cd app
cmake --preset App16K
cmake --build --preset App16K
cd ..
```

产物是 `app/build/App16K/app.bin`，烧录地址 `0x08004000`。

`Debug` 预设仍然链接在 `0x08000000`，用于“不经过 Bootloader、直接调试/独立运行”的场景。
两个预设各自用各自的 LD，不再共用一个地址配置。

Keil/IAR 则把 IROM1 改成 Start `0x08004000`、Size `0x3B800`。

> 不改链接地址的 App 即使能通过 UART/CAN 传完，Boot 也会因为
> “复位向量不在 App 区”而拒绝跳转，返回 `VERIFY`。

### 8.2 搬向量表

在 App 的 `main()` 最开头、`HAL_Init()` 之前调用：

```c
#include "boot_app.h"

int main(void)
{
    BootApp_Init();   // SCB->VTOR = 0x08004000
    HAL_Init();
    ...
}
```

> 如果 App 一定是从 Bootloader 跳进来的，Bootloader 在跳转前已经把
> `SCB->VTOR` 设成 `0x08004000`；`BootApp_Init()` 主要用于“调试器直接把
> PC 指到 App”或“App 自己又改了 VTOR”的情况。建议保留，成本只有一条寄存器写。

[app_side/boot_app.c](file:///c:/Users/zhouhaoen/OneDrive/Desktop/FreertosGUILab/bootloader/app_side/boot_app.c)

### 8.3 请求升级

App 里想升级时调用：

```c
BootApp_RequestUpgrade();   // 写 BKP_DR1=0xB007 + NVIC_SystemReset()
```

Boot 启动读到 `BKP_DR1 == 0xB007` 就不自动跳 App，停在升级模式等上位机。
之后用 UART 或 CAN 上位机发固件即可。

---

## 9. 编译与烧录

### 9.1 编译 Bootloader

```powershell
cd bootloader
cmake --preset MinSizeRel
cmake --build --preset MinSizeRel
cd ..
```

输出：

```text
bootloader/build/boot_uart.bin   9244 B
bootloader/build/boot_can.bin    9820 B
```

两版都在 16 KB Boot 区内（UART 56.4%，CAN 59.9%）。

### 9.2 编译 App（Bootloader 后面）

```powershell
cd app
cmake --preset App16K
cmake --build --preset App16K
cd ..
```

输出：

```text
app/build/App16K/app.bin    100512 B
```

`.isr_vector` 在 `0x08004000`，和 Boot 的 `BOOT_APP_BASE` 对齐。

### 9.3 烧录

1. 用 ST-Link / STM32CubeProgrammer 把 `boot_uart.bin` 或 `boot_can.bin`
   烧到 `0x08000000`。
2. 把 `app/build/App16K/app.bin` 烧到 `0x08004000`（首次可用 ST-Link）。
3. 之后升级就不再需要 ST-Link，用 UART/CAN 上位机即可。

> 不要烧 `app/build/Debug/app.bin`：那是独立运行的 App，链接在 `0x08000000`。
> 它误烧到 `0x08004000` 时，Boot 读到的“向量”其实是别的代码，
> 本次构建刚好被判为非法；但向量检查只是启发式，不能依赖它兜底。
> 配合 Bootloader 请始终用 `App16K` 预设。

### 9.4 上位机

```powershell
# UART
py -3 bootloader/tools/iap_host.py uart --port COM5 --baud 115200 app/build/App16K/app.bin

# CAN（以 SLCAN 为例，channel 是 USB-CAN 的串口）
py -3 bootloader/tools/iap_host.py can --interface slcan --channel COM6 --bitrate 500000 app/build/App16K/app.bin
```

> 本机 `python` 命令被 Windows 应用别名占用，直接用 `py -3`。
> 依赖：`pip install pyserial python-can`。
> CRC 自检：`py -3 bootloader/tools/iap_host.py --selftest`。

---

## 10. 和尚硅谷课程实现的对比

课程资料里有两套：

### 10.1 课程 UART 版

`01_bootloader演示案例/MDK-ARM/interface/Int_bootloader.c`

- 上位机先发 ASCII `start:len`，然后发裸 `.bin` 字节流；
- `HAL_UARTEx_ReceiveToIdle_IT` 收一段写一段；
- 2 秒没有新数据就认为传完；
- 只比较“收到的总长度 == start:len”，没有整包 CRC；
- 没有序号、没有 ACK、没有重传。

优点：简单，几十行就能跑。
缺点：串口丢一个字节就全错；只能靠“长度”判断，不能发现内容损坏；
不适合 CAN 这种必须分段的链路。

### 10.2 课程 CAN 版

`03_CAN完成程序升级/`

链路是：

```text
PC --UART--> 网关板 --CAN 裸 8 字节--> 目标板 App
                                      │
                                      ├─ 存外挂 W25Q32
                                      ├─ 写 EEPROM 更新标志
                                      └─ 复位 → Bootloader 从 W25Q32 搬到内部 Flash
```

- CAN 上就是连续 8 字节裸数据，没有帧头、序号、ACK；
- 每 256 字节 `HAL_Delay(100)` 防止目标处理不过来；
- 目标 App 先存外挂 Flash，再写 EEPROM 标志，复位后 Boot 搬运；
- 需要网关板 + W25Q32 + EEPROM。

### 10.3 本实现

- 没有网关板：PC 的 USB-CAN 直接连目标板 CAN1；
- 没有外挂 Flash：Bootloader 自己按页写内部 Flash；
- 有帧头、CRC16、整包 CRC32、16 位序号、8 帧一 ACK、PING 重传；
- UART 和 CAN 共用同一个核心状态机，只换 `port_*.c`；
- 有 `UPDATING/VALID` Meta，掉电不会跳半截 App。

> 课程 CAN 方案不是“CAN 不能直接升级”，而是它的目标板 App 在运行中不能
> 擦写自己，所以要先存外挂 Flash、复位后由 Boot 搬运。我们的方案是
> Bootloader 接管后直接写内部 Flash，省掉网关和外挂 Flash。

---

## 11. 验收清单

| # | 操作 | 预期 |
|---|---|---|
| 1 | 只烧 Boot，不烧 App，上电 | LED 100 ms 闪烁，串口打印 `app=invalid`，停在升级模式 |
| 2 | 烧 App（链接 `0x08004000`）+ Boot，上电 | 3 秒内不发送，自动跳 App |
| 3 | App 调用 `BootApp_RequestUpgrade()` | 复位后停在 Boot，不自动跳 |
| 4 | UART 发正确固件 | 进度到 100%，`UPDATE OK`，跳 App |
| 5 | CAN 发正确固件 | 同上，ACK 正常 |
| 6 | 传输到一半断电，再上电 | Meta=UPDATING，停在 Boot，不跳半截 App |
| 7 | 发错 CRC 的固件 | `END` 返回 `VERIFY`，不跳转 |
| 8 | 发链接在 `0x08000000` 的 App | `APP VECTOR INVALID`，不跳转 |
| 9 | CAN 拔掉终端电阻/总线 | ACK 超时；接回后 PING/重传可继续 |
| 10 | UART 拔线 5 秒 | Boot 打印 `rx timeout, abort`，回到等待 START |

---

## 12. 常见问题

### 12.1 START 没有 ACK

- Boot 没跑起来：确认烧到 `0x08000000`，复位后 LED 在闪。
- App 还在跑：3 秒窗口内没发 START；先调用 `BootApp_RequestUpgrade()`。
- UART：TX/RX 是否交叉，波特率是否 115200，USB-TTL 是否 3.3 V，是否共地。
- CAN：收发器供电/接线、H/L 是否接反、120 Ω、双方波特率是否一致；
  CAN 至少要有第二个节点 ACK，单板收不到自己的帧。

### 12.2 DATA 一直超时

- 上位机每 8 帧等 ACK；如果丢帧，Boot 的 `next_seq` 会停住。
  上位机会自动 `PING` 并回退重传，看日志里的 `重传: next_seq=...`。
- CAN 总线负载太高/终端不对，先降到 500 kbps。
- UART 环形缓冲溢出：确认没有在中断里打日志，波特率不要乱改。

### 12.3 END 返回 VERIFY

- `.bin` 链接地址不是 `0x08004000`。
- 发送的是 `.hex` / `.elf` 而不是 `.bin`。
- App 的向量表前 8 字节被改过（例如加了自定义头）。
- CRC32 算法/大小端不一致：用 `--selftest` 先验证上位机。

### 12.4 跳转后死机

- App 没调用 `BootApp_Init()`，中断还进 Boot 的向量表。
- App 链接地址和烧录地址不一致。
- App 的 `SystemInit()` 把 VTOR 又改回 0：
  `system_stm32f1xx.c` 里默认 `VECT_TAB_OFFSET=0`，需要改用
  `BootApp_Init()` 在 `HAL_Init()` 前重设，或改 `USER_VECT_TAB_ADDRESS`。
- App 栈顶不在 `0x20000000~0x2000C000`。

### 12.5 IDE 还是满屏红

- App 源码使用 `app/compile_commands.json`（在 `app/` 下运行预设后生成）。
- Bootloader 源码使用 `bootloader/compile_commands.json`。
- 旧的根目录 `compile_commands.json` 已删除，避免 clangd 选错编译库。
- 命令面板执行 `clangd: Restart language server`，或重开窗口。
- `app/key/key.c` 第 16 行在 `#ifdef BM_BAREMETAL` 内，灰显不是错误。

---

## 13. 文件索引

```text
app/                              App 工程（独立 CMake 工程）
├─ CMakeLists.txt                 App 顶层
├─ CMakePresets.json              Debug / App16K
├─ user_sources.cmake             App 源文件收集
├─ cmake/
│  ├─ gcc-arm-none-eabi.cmake     Debug 工具链
│  ├─ app16k-toolchain.cmake      App16K 工具链
│  └─ stm32cubemx/CMakeLists.txt  App 的 HAL/启动文件
├─ linker/
│  ├─ STM32F103_APP.ld            App  0x08004000，238 KB
│  └─ STM32F103_DEBUG.ld          Debug 0x08000000，256 KB
├─ build/                         App16K / Debug 生成物
├─ Core/                          main / MSP / 系统
├─ freeRTOS/                      FreeRTOS 内核
├─ DmmAndGui/ LCD/ key/           UI/业务/按键
├─ DRivers/                       lcd.a
└─ FreertosGUILab.ioc

bootloader/                       Bootloader 工程（独立 CMake 工程）
├─ CMakeLists.txt                 两个目标：boot_uart / boot_can
├─ CMakePresets.json              MinSizeRel
├─ cmake/arm-none-eabi.cmake      Cortex-M3 工具链
├─ linker/STM32F103_BOOT.ld       Boot 0x08000000，16 KB
├─ tools/iap_host.py              UART/CAN 上位机 + CRC 自检
├─ build/                         Boot 生成物
├─ Inc/
│  ├─ boot.h                      分区、协议、CRC 声明
│  ├─ boot_port.h                 传输层接口
│  ├─ boot_flash.h                Flash/Meta
│  ├─ boot_core.h                 状态机/跳转
│  └─ stm32f1xx_hal_conf.h        打开 CAN 模块
├─ Src/
│  ├─ main.c                      72 MHz、日志、主循环
│  ├─ boot_proto.c                CRC16/CRC32、帧编码、UART 日志
│  ├─ boot_flash.c                页擦除/半字写入/Meta
│  ├─ boot_core.c                 状态机、ACK、跳转
│  ├─ port_uart.c                 USART1 4 KB 环形缓冲 + 帧解析
│  └─ port_can.c                  CAN1 500 kbps + FIFO0 + 8 字节拆装
├─ app_side/
│  ├─ boot_app.h
│  └─ boot_app.c                  VTOR + BKP 请求升级
└─ compile_commands.json          clangd 索引（构建时复制）

shared/
├─ third_party/stm32cube_f1/      HAL/CMSIS
├─ startup_stm32f103xe.s
└─ system_stm32f1xx.c

docs/
├─ Bootloader_UART_CAN/           笔记和图
└─ FreertosGUILab_LINKER/         可整个拖到桌面的对照副本

legacy/                           旧链接脚本/旧工具链
```

图：

- [01_flash_map.png](diagrams/01_flash_map.png)
- [02_boot_flow.png](diagrams/02_boot_flow.png)
- [03_uart_frame.png](diagrams/03_uart_frame.png)
- [04_can_sequence.png](diagrams/04_can_sequence.png)
- [05_link_topology.png](diagrams/05_link_topology.png)
- [06_can_frame.png](diagrams/06_can_frame.png)
- [07_two_projects_two_ld.png](diagrams/07_two_projects_two_ld.png)
- [08_build_flow.png](diagrams/08_build_flow.png)
- [09_ld_split_steps.png](diagrams/09_ld_split_steps.png)
- [10_project_structure.png](diagrams/10_project_structure.png)
- [11_repo_layout_compare.png](diagrams/11_repo_layout_compare.png)
