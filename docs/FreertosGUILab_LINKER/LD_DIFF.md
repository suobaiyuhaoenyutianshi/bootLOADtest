# 三份 LD 的关系（只看 FLASH 那一行）

工程里现在有三份链接脚本：

| 文件 | 给谁用 | FLASH ORIGIN | FLASH LENGTH | 产物 |
|---|---|---|---|---|
| `app/linker/STM32F103_DEBUG.ld` | `Debug` 预设（独立运行） | `0x08000000` | `256K` | `app/build/Debug/app.bin` |
| `bootloader/linker/STM32F103_BOOT.ld` | Bootloader 工程 | `0x08000000` | `16K` | `bootloader/build/boot_uart.bin` / `boot_can.bin` |
| `app/linker/STM32F103_APP.ld` | `App16K` 预设 | `0x08004000` | `238K` | `app/build/App16K/app.bin` |

## 唯一的“功能差异”就是这一行

原版：

```ld
FLASH (rx) : ORIGIN = 0x8000000, LENGTH = 256K
```

Bootloader：

```ld
FLASH (rx) : ORIGIN = 0x8000000, LENGTH = 16K
```

App：

```ld
FLASH (rx) : ORIGIN = 0x8004000, LENGTH = 238K
```

其他部分完全一样：

- RAM：`0x20000000` / 48K；
- `.isr_vector`、`.text`、`.rodata`、`.data`、`.bss` 的排列顺序；
- 栈/堆大小、TLS 段、`libc.a` 丢弃规则；
- 启动文件、HAL、FreeRTOS 的编译参数。

顶部注释不同，只是说明用途，不影响链接结果。

## `ORIGIN` 和 `LENGTH` 分别管什么

- `ORIGIN`：链接器把 `.isr_vector` 放在哪。
  - Boot：`0x08000000` → CPU 复位从这里取 SP/PC；
  - App：`0x08004000` → Boot 跳转后从这里取 SP/PC。
- `LENGTH`：这个程序最多能占多大。
  - Boot 超过 16K → 链接报错 `region FLASH overflowed`；
  - App 超过 238K → 同样报错。

所以：

- 不是“把一份 LD 拆成两半”，而是**两个程序各链接一次，各用一份 LD**；
- Boot 工程只拿 `STM32F103_BOOT.ld`；
- App 工程只拿 `STM32F103_APP.ld`；
- `Debug` 用 `app/linker/STM32F103_DEBUG.ld`（原版 256K），不配合 Bootloader。

## 谁选择哪份 LD

```text
bootloader/CMakeLists.txt
  └─ -T bootloader/linker/STM32F103_BOOT.ld

app/CMakePresets.json 里的 App16K
  └─ app/cmake/app16k-toolchain.cmake
       └─ -T app/linker/STM32F103_APP.ld

app/CMakePresets.json 里的 Debug
  └─ app/cmake/gcc-arm-none-eabi.cmake
       └─ -T app/linker/STM32F103_DEBUG.ld
```

## 链接时到底发生什么

不是“一次链接喂两份 LD”，而是两次独立链接：

```text
Bootloader：
  gcc ... -T bootloader/linker/STM32F103_BOOT.ld ... -o boot_uart
  objcopy -> boot_uart.bin

App16K：
  gcc ... -T app/linker/STM32F103_APP.ld ... -o FreertosGUILab.elf
  objcopy -> app.bin
```

- Boot 的链接命令里只有 BOOT LD；
- App 的链接命令里只有 APP LD；
- 两个 bin 分别烧到 `0x08000000` 和 `0x08004000`，不会合并。

## 地址相关只需要改这些

| 文件 | 改什么 | 现在 |
|---|---|---|
| `bootloader/CMakeLists.txt` | `-T` 路径 | `bootloader/linker/STM32F103_BOOT.ld` |
| `app/cmake/app16k-toolchain.cmake` | `-T` 路径 | `app/linker/STM32F103_APP.ld` |
| `bootloader/linker/STM32F103_BOOT.ld` | FLASH `LENGTH` | `16K` |
| `app/linker/STM32F103_APP.ld` | FLASH `ORIGIN/LENGTH` | `0x08004000 / 238K` |

C 源码不需要为了地址改动。

## 对应 Keil

- Bootloader 工程：IROM1 Start `0x08000000`，Size `0x4000`；
- App 工程：IROM1 Start `0x08004000`，Size `0x3B800`；
- 独立调试工程：IROM1 Start `0x08000000`，Size `0x40000`。

这就是 Keil 的“两个工程、两套 IROM1”，和 GCC 的“两份 LD、两个 `-T`”是同一件事。
