# =============================================================================
# Bootloader 独立工程：一次编译出两个可执行文件
#
#   boot_uart.bin -> UART 升级版（USART1）
#   boot_can.bin  -> CAN  升级版（CAN1）
#
# 两者共用：
#   - 升级状态机/Flash/Meta/CRC：Src/boot_core.c、boot_flash.c、boot_proto.c
#   - HAL/启动文件/系统时钟：shared/third_party + shared/system_stm32f1xx.c
# 只有传输层不同：
#   - boot_uart 链接 Src/port_uart.c
#   - boot_can  链接 Src/port_can.c
#
# 链接脚本 linker/STM32F103_BOOT.ld 把整个程序放在 0x08000000、大小 16 KB。
# 这个 linker/ 就在 bootloader/ 内部，打开 bootloader/ 就能单独构建。
# 注意：这个工程和主 App 工程是两个独立的 elf/bin，不会链接在一起。
# =============================================================================
cmake_minimum_required(VERSION 3.22)

project(FreertosGUILab_Bootloader C ASM)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# 供 clangd 索引 bootloader 目录，避免 IDE 按“无编译参数”报假错误
set(CMAKE_EXPORT_COMPILE_COMMANDS TRUE)

# 把 build/compile_commands.json 复制到 bootloader/ 根目录，
# 这样只打开 bootloader/ 文件夹时，clangd 也能找到编译库。
add_custom_target(boot_clangd ALL
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${CMAKE_BINARY_DIR}/compile_commands.json
            ${CMAKE_SOURCE_DIR}/compile_commands.json
    COMMENT "Copy compile_commands.json for clangd")

set(HAL_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../shared/third_party/stm32cube_f1)

# -----------------------------------------------------------------------------
# 公共源文件：两个目标都编译这一份
# -----------------------------------------------------------------------------
set(BOOT_COMMON_SRC
    Src/main.c
    Src/boot_proto.c
    Src/boot_flash.c
    Src/boot_core.c
    ../shared/system_stm32f1xx.c
    ../shared/startup_stm32f103xe.s
    ${HAL_ROOT}/STM32F1xx_HAL_Driver/Src/stm32f1xx_hal.c
    ${HAL_ROOT}/STM32F1xx_HAL_Driver/Src/stm32f1xx_hal_cortex.c
    ${HAL_ROOT}/STM32F1xx_HAL_Driver/Src/stm32f1xx_hal_gpio.c
    ${HAL_ROOT}/STM32F1xx_HAL_Driver/Src/stm32f1xx_hal_gpio_ex.c
    ${HAL_ROOT}/STM32F1xx_HAL_Driver/Src/stm32f1xx_hal_rcc.c
    ${HAL_ROOT}/STM32F1xx_HAL_Driver/Src/stm32f1xx_hal_rcc_ex.c
    ${HAL_ROOT}/STM32F1xx_HAL_Driver/Src/stm32f1xx_hal_flash.c
    ${HAL_ROOT}/STM32F1xx_HAL_Driver/Src/stm32f1xx_hal_flash_ex.c
    ${HAL_ROOT}/STM32F1xx_HAL_Driver/Src/stm32f1xx_hal_pwr.c
    ${HAL_ROOT}/STM32F1xx_HAL_Driver/Src/stm32f1xx_hal_uart.c
    ${HAL_ROOT}/STM32F1xx_HAL_Driver/Src/stm32f1xx_hal_can.c
    ${HAL_ROOT}/STM32F1xx_HAL_Driver/Src/stm32f1xx_hal_dma.c
)

# -----------------------------------------------------------------------------
# 头文件搜索路径：bootloader/Inc 必须排第一，
# 这样会优先用 bootloader 自己的 stm32f1xx_hal_conf.h（打开了 CAN 模块），
# 而不是主工程的 Core/Inc 那份（没开 CAN）。
# -----------------------------------------------------------------------------
set(BOOT_INCLUDE_DIRS
    ${CMAKE_CURRENT_SOURCE_DIR}/Inc
    ${HAL_ROOT}/STM32F1xx_HAL_Driver/Inc
    ${HAL_ROOT}/STM32F1xx_HAL_Driver/Inc/Legacy
    ${HAL_ROOT}/CMSIS/Device/ST/STM32F1xx/Include
    ${HAL_ROOT}/CMSIS/Include
)

# -----------------------------------------------------------------------------
# 生成一个 Bootloader 目标
#   target_name      : boot_uart / boot_can
#   port_source      : 对应传输层 port_uart.c / port_can.c
#   transport_define : 编译宏，main.c 用它打印当前传输方式
#
# 链接脚本固定为 ld/STM32F103_boot.ld（0x08000000 + 16 KB）。
# 链接成功后自动生成 .bin/.hex，方便 STM32CubeProgrammer 直接烧录。
# -----------------------------------------------------------------------------
function(boot_add_target target_name port_source transport_define)
    add_executable(${target_name} ${BOOT_COMMON_SRC} ${port_source})

    target_include_directories(${target_name} PRIVATE ${BOOT_INCLUDE_DIRS})
    target_compile_definitions(${target_name} PRIVATE
        STM32F103xE
        USE_HAL_DRIVER
        ${transport_define}
    )
    target_link_options(${target_name} PRIVATE
        -T ${CMAKE_CURRENT_SOURCE_DIR}/linker/STM32F103_BOOT.ld
        -Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/${target_name}.map
    )

    add_custom_command(TARGET ${target_name} POST_BUILD
        COMMAND ${CMAKE_OBJCOPY} -O binary
                $<TARGET_FILE:${target_name}>
                ${CMAKE_CURRENT_BINARY_DIR}/${target_name}.bin
        COMMAND ${CMAKE_OBJCOPY} -O ihex
                $<TARGET_FILE:${target_name}>
                ${CMAKE_CURRENT_BINARY_DIR}/${target_name}.hex
        COMMENT "Generating ${target_name}.bin/.hex"
    )
endfunction()

# 两个目标：二选一烧到 0x08000000，不要同时烧
boot_add_target(boot_uart Src/port_uart.c BOOT_TRANSPORT_UART)
boot_add_target(boot_can  Src/port_can.c  BOOT_TRANSPORT_CAN)
