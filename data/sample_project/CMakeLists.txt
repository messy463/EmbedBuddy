cmake_minimum_required(VERSION 3.20)

project(sample_stm32f103 C ASM)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# STM32CubeF1 HAL 驱动（由本机 CubeF1 固件包提供）
set(CUBE_FW_DIR "$ENV{USERPROFILE}/STM32Cube/Repository/STM32Cube_FW_F1_V1.8.7" CACHE PATH "STM32CubeF1 path")

file(GLOB_RECURSE APP_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/Core/Src/*.c")

add_executable(${PROJECT_NAME}
    ${APP_SOURCES}
    "${CUBE_FW_DIR}/Drivers/CMSIS/Device/ST/STM32F1xx/Source/Templates/system_stm32f1xx.c"
    "${CUBE_FW_DIR}/Drivers/CMSIS/Device/ST/STM32F1xx/Source/Templates/gcc/startup_stm32f103xb.s"
)

target_include_directories(${PROJECT_NAME} PRIVATE
    Core/Inc
    "${CUBE_FW_DIR}/Drivers/STM32F1xx_HAL_Driver/Inc"
    "${CUBE_FW_DIR}/Drivers/CMSIS/Device/ST/STM32F1xx/Include"
    "${CUBE_FW_DIR}/Drivers/CMSIS/Include"
)

target_compile_definitions(${PROJECT_NAME} PRIVATE
    STM32F103xB
    USE_HAL_DRIVER
)

target_compile_options(${PROJECT_NAME} PRIVATE
    -mcpu=cortex-m3 -mthumb -Os -ffunction-sections -fdata-sections -Wall
)

target_link_options(${PROJECT_NAME} PRIVATE
    -mcpu=cortex-m3 -mthumb
    -T${CMAKE_CURRENT_SOURCE_DIR}/STM32F103C8TX_FLASH.ld
    --specs=nano.specs --specs=nosys.specs
    -Wl,--gc-sections
)
