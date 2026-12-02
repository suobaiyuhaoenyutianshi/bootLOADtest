# 两个独立固件（不是合并的）

| 文件 | 给谁 | 链接地址 | 烧到 | 说明 |
|---|---|---|---|---|
| `boot_uart.bin` | UART 版 Bootloader | `0x08000000` | `0x08000000` | 用 UART 升级时选它 |
| `boot_can.bin` | CAN 版 Bootloader | `0x08000000` | `0x08000000` | 用 CAN 升级时选它 |
| `app16k.bin` | App（App16K 预设） | `0x08004000` | `0x08004000` | 两个 Bootloader 共用 |

## 规则

1. **Bootloader 二选一**：`boot_uart.bin` 和 `boot_can.bin` 都占 `0x08000000`，
   不要两个都烧，后烧的会覆盖前一个。
2. **App 单独一个**：`app16k.bin` 烧到 `0x08004000`。
3. **不要合并**：Bootloader 和 App 是两个独立的 bin，各自有各自的向量表。
4. **不要烧 Debug 的 App**：`build/Debug/app.bin` 链接在 `0x08000000`，
   只能独立运行，不能放到 Boot 后面。

## 为什么地址不同

- Bootloader 必须从 `0x08000000` 开始：CPU 复位后从这里取初始 SP 和 Reset_Handler。
- App 必须从 `0x08004000` 开始：前 16 KB 已经被 Bootloader 占用。
- App 的 LD 里写的是：

```ld
FLASH (rx) : ORIGIN = 0x08004000, LENGTH = 238K
```

链接器按这个 LD 生成 App 的绝对地址；`.bin` 本身不带地址，
所以烧录时必须把它写到 `0x08004000`。

## 烧录顺序

```text
1. boot_uart.bin 或 boot_can.bin  -> 0x08000000
2. app16k.bin                     -> 0x08004000
3. 复位
```

之后 OTA 升级只发 `app16k.bin`（或重新编译的 App），不再动 Bootloader。
