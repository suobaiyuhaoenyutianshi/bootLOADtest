# =============================================================================
# C8T6 板卡上位机（方案 B2）独立工程
#
#   PC ──USART2──> C8T6 ──USART1──> RCT6 Bootloader
#
# 产物：board_host.bin -> 烧到 STM32F103C8T6 的 0x08000000
#
# 说明：
#   - 本工程复用 shared/ 里的 HAL、CMSIS、system_stm32f1xx.c 和启动文件；
#   - 启动文件目前用 shared/startup_stm32f103xe.s（高容量 XE 的向量表），
#     在 C8 上可以运行，但会多占一点 Flash；
#     正式产品建议换成 startup_stm32f103xb.s，并把 STM32F103xE 改成 STM32F103xB；
#   - 链接脚本 linker/STM32F103C8_HOST.ld 是 64 KB Flash / 20 KB RAM。
# =============================================================================
cmake_minimum_required(VERSION 3.22)

project(STM32F103C8_BoardHost C ASM)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS TRUE)

set(HAL_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../shared/third_party/stm32cube_f1)

# 供 clangd 索引：把 build/compile_commands.json 复制到工程根目录
add_custom_target(host_clangd ALL
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${CMAKE_BINARY_DIR}/compile_commands.json
            ${CMAKE_SOURCE_DIR}/compile_commands.json
    COMMENT "Copy compile_commands.json for clangd")

set(HOST_SRC
    Src/main.c
    Src/host_proto.c
    Src/host_core.c
    Src/port_uart.c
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
    ${HAL_ROOT}/STM32F1xx_HAL_Driver/Src/stm32f1xx_hal_dma.c
)

add_executable(board_host ${HOST_SRC})

target_include_directories(board_host PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/Inc
    ${HAL_ROOT}/STM32F1xx_HAL_Driver/Inc
    ${HAL_ROOT}/STM32F1xx_HAL_Driver/Inc/Legacy
    ${HAL_ROOT}/CMSIS/Device/ST/STM32F1xx/Include
    ${HAL_ROOT}/CMSIS/Include
)

target_compile_definitions(board_host PRIVATE
    STM32F103xE
    USE_HAL_DRIVER
)

target_link_options(board_host PRIVATE
    -T ${CMAKE_CURRENT_SOURCE_DIR}/linker/STM32F103C8_HOST.ld
    -Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/board_host.map
)

add_custom_command(TARGET board_host POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} -O binary
            $<TARGET_FILE:board_host>
            ${CMAKE_CURRENT_BINARY_DIR}/board_host.bin
    COMMAND ${CMAKE_OBJCOPY} -O ihex
            $<TARGET_FILE:board_host>
            ${CMAKE_CURRENT_BINARY_DIR}/board_host.hex
    COMMENT "Generating board_host.bin/.hex"
)
