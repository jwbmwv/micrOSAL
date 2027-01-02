# SPDX-FileCopyrightText: 2026 James Baldwin
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20)
project(microsal_freertos_arm_target C CXX ASM)

include(FetchContent)

get_filename_component(MICROSAL_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(FREERTOS_PORT GCC_ARM_CM4F CACHE STRING "FreeRTOS Cortex-M4F port")

add_library(freertos_config INTERFACE)
target_include_directories(freertos_config SYSTEM INTERFACE "${CMAKE_CURRENT_LIST_DIR}")

FetchContent_Declare(
    FreeRTOS_Kernel
    GIT_REPOSITORY https://github.com/FreeRTOS/FreeRTOS-Kernel.git
    GIT_TAG V11.1.0
    GIT_SHALLOW ON
)
FetchContent_MakeAvailable(FreeRTOS_Kernel)

set(OSAL_BACKEND FREERTOS CACHE STRING "MicrOSAL backend" FORCE)
set(MICROSAL_BUILD_TESTS OFF CACHE BOOL "Disable hosted tests in target build" FORCE)
set(OSAL_FREERTOS_TICK_BITS 32 CACHE STRING "FreeRTOS native tick width" FORCE)
set(OSAL_RTOS_INCLUDE_DIR
    "${CMAKE_CURRENT_LIST_DIR};${freertos_kernel_SOURCE_DIR}/include;${freertos_kernel_SOURCE_DIR}/portable/GCC/ARM_CM4F"
    CACHE STRING "FreeRTOS target headers" FORCE
)
add_subdirectory("${MICROSAL_ROOT}" microsal)
