# Bootloader / App 两套链接配置

这个文件夹是从 `FreertosGUILab` 复制出来的“看得见”的三份 LD，用来对照。
把它整个拖到桌面，就是 `Desktop\FreertosGUILab_LINKER`。

## 两个程序，两套地址

| 文件 | 给谁用 | 链接地址 | 产物 | 烧到 |
|---|---|---|---|---|
| `STM32F103_BOOT.ld` | Bootloader | `0x08000000` / 16 KB | `boot_uart.bin` 或 `boot_can.bin` | `0x08000000` |
| `STM32F103_APP.ld` | App（App16K 预设） | `0x08004000` / 238 KB | `app.bin` | `0x08004000` |

![两个工程两套 LD](07_two_projects_two_ld.png)

## 三份 LD 的实际差异

`STM32F103_DEBUG.ld`（Debug 独立运行，原版 256K）：

```ld
FLASH (rx) : ORIGIN = 0x8000000, LENGTH = 256K
```

Bootloader `STM32F103_BOOT.ld`：

```ld
FLASH (rx) : ORIGIN = 0x8000000, LENGTH = 16K
```

App `STM32F103_APP.ld`：

```ld
FLASH (rx) : ORIGIN = 0x8004000, LENGTH = 238K
```

**除了 FLASH 这一行和顶部注释，RAM、`.isr_vector`、`.text`、`.data`、`.bss`、
栈堆大小、TLS 段全部一样。**

详细 diff 见 `LD_DIFF.md`。

## LD 是怎么“分开”的

![官方 LD 拆成两份](09_ld_split_steps.png)

不是一次链接用两份 LD，而是两次独立链接：

```text
Bootloader：
  gcc ... -T bootloader/linker/STM32F103_BOOT.ld ... -> boot_uart.bin

App16K：
  gcc ... -T app/linker/STM32F103_APP.ld ... -> app.bin
```

Boot 的链接命令里只有 BOOT LD；App 的链接命令里只有 APP LD。
两个 bin 分别烧到 `0x08000000` 和 `0x08004000`，不会合并。

## 为什么不能只用一个 LD

- 一个 LD 只能给“一个程序”分配地址；
- Boot 和 App 是两个独立的二进制，向量表不能叠在同一个地址；
- 如果 App 也用 `0x08000000`：
  - 烧到 `0x08000000` 会把 Boot 覆盖；
  - 烧到 `0x08004000`，Boot 读到的“向量”其实是别的代码，
    本次 Debug 构建刚好被判非法（`APP VECTOR INVALID`），但不要依赖这个检查兜底。

## 仓库里怎么编译

```powershell
# Bootloader：链接 0x08000000（在 bootloader/ 目录）
cd bootloader
cmake --preset MinSizeRel
cmake --build --preset MinSizeRel
cd ..

# App：链接 0x08004000（在 app/ 目录）
cd app
cmake --preset App16K
cmake --build --preset App16K
cd ..
```

产物：

- `bootloader/build/boot_uart.bin` 或 `boot_can.bin`
- `app/build/App16K/app.bin`

本文件夹的 `output/` 已经放了当前编译出来的三个 bin：

- `boot_uart.bin` 或 `boot_can.bin` → `0x08000000`
- `app16k.bin` → `0x08004000`

## 一次编译会出两个 bin 吗

不会。Bootloader 和 App 是两个独立构建：

```text
Bootloader 构建 -> boot_uart.bin / boot_can.bin
App16K 构建    -> app.bin
```

两个 bin 分别烧到两个区域，互不覆盖（除非烧录工具勾了 Full chip erase）。

## 调试哪部分

| 想调什么 | 用哪个构建 | 地址 | 会不会覆盖 Boot |
|---|---|---|---|
| Bootloader | `bootloader` 工程 | `0x08000000` | 写的就是 Boot |
| Boot 后面的 App | `App16K` 预设 | `0x08004000` | 不会 |
| 独立 App | `Debug` 预设 | `0x08000000` | **会覆盖 Boot** |

## Debug 和 App16K 的区别

| 预设 | LD | 链接地址 | 用途 |
|---|---|---|---|
| `Debug` | `app/linker/STM32F103_DEBUG.ld` | `0x08000000` / 256 KB | 不用 Bootloader，直接 ST-Link 调试/运行 |
| `App16K` | `app/linker/STM32F103_APP.ld` | `0x08004000` / 238 KB | 放在 Bootloader 后面，配合 OTA 升级 |

## 仓库结构：现在 vs 推荐

![现在 vs 推荐](11_repo_layout_compare.png)

现在已经按 Hodea / MCUboot 常见做法迁移：一个仓库，`app/`、`bootloader/`、`shared/` 兄弟目录。
每个项目都有自己的 `linker/`、`cmake/`、`build/`：
- App：`app/linker/`、`app/build/`
- Boot：`bootloader/linker/`、`bootloader/build/`、`bootloader/tools/`
- HAL 共用源码在 `shared/`。
详细资料见主笔记 0.6 / 0.7。

## 为什么这个桌面副本不能直接编译

这个文件夹只是对照用的副本，真正参与构建的 LD 在：
- `app/linker/STM32F103_APP.ld`、`app/linker/STM32F103_DEBUG.ld`
- `bootloader/linker/STM32F103_BOOT.ld`

实际编译请分别打开 `app/` 或 `bootloader/`，用各自的预设。
