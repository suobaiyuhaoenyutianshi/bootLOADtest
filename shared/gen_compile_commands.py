#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""生成 shared/compile_commands.json（仅供 clangd 使用）。

shared/ 不是 CMake 工程（它是三个工程共用的 HAL/CMSIS），
所以没有 CMake 自动生成的编译库。这个脚本给 shared 下每个 .c
生成一条“能解析 HAL 头文件”的编译命令，避免从根目录打开工作区时
clangd 报 stm32f1xx.h not found / unknown type name。

用法（在仓库根目录）：
    python shared/gen_compile_commands.py

新增/删除 shared 下的 .c 后重新运行一次即可。
"""

import json
import os
from pathlib import Path

HERE = Path(__file__).resolve().parent          # .../FreertosGUILab/shared
ROOT = HERE.parent                              # .../FreertosGUILab

# 允许用环境变量指定编译器；默认用当前机器上的 arm-none-eabi-gcc。
CC = os.environ.get(
    "ARM_GCC",
    r"C:/stm32configuration/arm-gnu-toolchain-15.3.rel1-mingw-w64-x86_64-arm-none-eabi/bin/arm-none-eabi-gcc.exe",
)

INCLUDES = [
    ROOT / "shared/third_party/stm32cube_f1/STM32F1xx_HAL_Driver/Inc",
    ROOT / "shared/third_party/stm32cube_f1/STM32F1xx_HAL_Driver/Inc/Legacy",
    ROOT / "shared/third_party/stm32cube_f1/CMSIS/Device/ST/STM32F1xx/Include",
    ROOT / "shared/third_party/stm32cube_f1/CMSIS/Include",
    ROOT / "bootloader/Inc",   # 提供 stm32f1xx_hal_conf.h
]


def main() -> None:
    entries = []
    for path in sorted(HERE.rglob("*.c")):
        rel = path.relative_to(HERE).as_posix()
        cmd = " ".join(
            [CC, "-DSTM32F103xE", "-DUSE_HAL_DRIVER"]
            + ["-I" + p.as_posix() for p in INCLUDES]
            + ["-mcpu=cortex-m3", "-mthumb", "-std=gnu11", "-c", rel]
        )
        entries.append(
            {
                "directory": HERE.as_posix(),
                "command": cmd,
                "file": rel,
            }
        )

    out = HERE / "compile_commands.json"
    out.write_text(json.dumps(entries, indent=2) + "\n", encoding="utf-8")
    print(f"wrote {out} ({len(entries)} entries)")


if __name__ == "__main__":
    main()
