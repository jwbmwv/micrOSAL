# SPDX-FileCopyrightText: 2026 James Baldwin
# SPDX-License-Identifier: Apache-2.0

#
# embOS backend harness for QEMU mps2-an385 (Cortex-M3). Not part of CI: embOS is licensed by SEGGER.
#
#   cmake -S tests/embos -B build-embos -DOSAL_EMBOS_ACCEPT_SEGGER_SFL=ON
#   cmake --build build-embos && ctest --test-dir build-embos --output-on-failure
#
# Either point OSAL_EMBOS_DIR at an embOS tree that contains Include/GCC/RTOS.h and Library/GCC/libosT7L<mode>.a,
# or set OSAL_EMBOS_ACCEPT_SEGGER_SFL=ON to download SEGGER's CMSIS-embOS pack, which is covered by the SEGGER
# Friendly License (non-commercial use and evaluation only; read License.txt in the pack).
cmake_minimum_required(VERSION 3.20)

if(NOT CMAKE_TOOLCHAIN_FILE)
    set(CMAKE_TOOLCHAIN_FILE "${CMAKE_CURRENT_LIST_DIR}/toolchain.cmake")
endif()

project(microsal_embos_tests LANGUAGES C CXX)

set(OSAL_EMBOS_DIR "" CACHE PATH "embOS tree with Include/GCC and Library/GCC")
option(OSAL_EMBOS_ACCEPT_SEGGER_SFL "Download the SEGGER CMSIS-embOS pack under the SEGGER Friendly License" OFF)
set(OSAL_EMBOS_LIBMODE "DP" CACHE STRING "embOS library mode (XR, R, S, SP, D, DP, DT)")
set(OSAL_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." CACHE PATH "micrOSAL root")

if(NOT OSAL_EMBOS_DIR)
    if(NOT OSAL_EMBOS_ACCEPT_SEGGER_SFL)
        message(FATAL_ERROR
            "Set OSAL_EMBOS_DIR to an embOS installation, or set OSAL_EMBOS_ACCEPT_SEGGER_SFL=ON to download "
            "SEGGER's CMSIS-embOS pack under the SEGGER Friendly License.")
    endif()
    set(pack "${CMAKE_BINARY_DIR}/SEGGER.CMSIS-embOS.1.1.1.pack")
    if(NOT EXISTS "${CMAKE_BINARY_DIR}/embos-pack/Middlewares/Third_Party/embOS/Include/GCC/RTOS.h")
        file(DOWNLOAD "https://download.segger.com/cmsis/SEGGER.CMSIS-embOS.1.1.1.pack" "${pack}"
             EXPECTED_HASH SHA256=5f4042d6c1d9f1560e0846d0b9dc5bb25215c2b918b101493bd5c878d175df84
             STATUS download_status)
        list(GET download_status 0 download_code)
        if(NOT download_code EQUAL 0)
            message(FATAL_ERROR "CMSIS-embOS pack download failed: ${download_status}")
        endif()
        file(ARCHIVE_EXTRACT INPUT "${pack}" DESTINATION "${CMAKE_BINARY_DIR}/embos-pack"
             PATTERNS "Middlewares/Third_Party/embOS/Include/*" "Middlewares/Third_Party/embOS/Library/GCC/*")
    endif()
    set(OSAL_EMBOS_DIR "${CMAKE_BINARY_DIR}/embos-pack/Middlewares/Third_Party/embOS")
endif()

set(embos_lib "${OSAL_EMBOS_DIR}/Library/GCC/libosT7L${OSAL_EMBOS_LIBMODE}.a")
if(NOT EXISTS "${OSAL_EMBOS_DIR}/Include/GCC/RTOS.h" OR NOT EXISTS "${embos_lib}")
    message(FATAL_ERROR "embOS headers or ${embos_lib} not found under ${OSAL_EMBOS_DIR}")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(test_embos
    src/main.cpp
    src/startup.c
    "${OSAL_ROOT}/src/embos/embos_backend.cpp"
    "${OSAL_ROOT}/src/common/abi_guard.cpp"
    "${OSAL_ROOT}/src/common/osal_c.cpp")
set_target_properties(test_embos PROPERTIES SUFFIX ".elf")
target_include_directories(test_embos PRIVATE
    src
    "${OSAL_ROOT}/include"
    "${OSAL_EMBOS_DIR}/Include/GCC"
    "${OSAL_EMBOS_DIR}/Include")
target_compile_definitions(test_embos PRIVATE OSAL_BACKEND_EMBOS OS_LIBMODE_${OSAL_EMBOS_LIBMODE})
target_compile_options(test_embos PRIVATE -O1 -g -Wall -Wextra)
target_link_options(test_embos PRIVATE "-T${CMAKE_CURRENT_LIST_DIR}/mps2_an385.ld" -Wl,--no-warn-rwx-segments)
target_link_options(test_embos PRIVATE
    "LINKER:--wrap=OS_TIME_GetTicks32"
    "LINKER:--wrap=OS_TASK_Delay"
    "LINKER:--wrap=OS_MUTEX_LockTimed"
    "LINKER:--wrap=OS_SEMAPHORE_TakeTimed"
    "LINKER:--wrap=OS_EVENT_GetMask"
    "LINKER:--wrap=OS_EVENT_GetMaskTimed"
    "LINKER:--wrap=OS_EVENT_GetMaskBlocked"
    "LINKER:--wrap=OS_TASKEVENT_GetSingleTimed")
target_link_libraries(test_embos PRIVATE "${embos_lib}")

find_program(QEMU_SYSTEM_ARM qemu-system-arm)
if(QEMU_SYSTEM_ARM)
    enable_testing()
    add_test(NAME test_embos
             COMMAND "${QEMU_SYSTEM_ARM}" -M mps2-an385 -nographic -monitor none -serial none
                     -semihosting-config enable=on,target=native -kernel "$<TARGET_FILE:test_embos>")
    set_tests_properties(test_embos PROPERTIES TIMEOUT 120 FAIL_REGULAR_EXPRESSION "FAIL:|FATAL:")
else()
    message(WARNING "qemu-system-arm not found; test_embos is built but not registered with CTest")
endif()
