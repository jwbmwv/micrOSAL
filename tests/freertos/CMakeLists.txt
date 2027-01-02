# SPDX-FileCopyrightText: 2026 James Baldwin
# SPDX-License-Identifier: Apache-2.0

# tests/freertos/CMakeLists.txt
#
# Self-contained FreeRTOS test build.
# Uses the FreeRTOS-Kernel POSIX simulation port so the tests run as an
# ordinary Linux/macOS process — no cross-compiler or QEMU required.
#
# Build & run:
#   cmake -B build-freertos tests/freertos -DCMAKE_BUILD_TYPE=Debug
#   cmake --build build-freertos -j$(nproc)
#   ctest --test-dir build-freertos --output-on-failure

cmake_minimum_required(VERSION 3.20)
project(microsal_freertos_tests CXX C)

set(CMAKE_CXX_STANDARD          20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS        OFF)
set(CMAKE_C_STANDARD            11)

include(${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/osal_diagnostics.cmake)

include(FetchContent)

# ---------------------------------------------------------------------------
# FreeRTOS-Kernel (POSIX simulation port)
# ---------------------------------------------------------------------------
# The V11 FreeRTOS-Kernel cmake expects a `freertos_config` INTERFACE library
# that exposes the directory containing FreeRTOSConfig.h.
add_library(freertos_config INTERFACE)
target_include_directories(freertos_config SYSTEM INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}   # our FreeRTOSConfig.h lives here
)

set(FREERTOS_PORT GCC_POSIX CACHE INTERNAL "FreeRTOS port selection")
set(FREERTOS_HEAP "3"       CACHE INTERNAL "FreeRTOS heap selection (3 = wrap malloc)")

option(OSAL_FREERTOS_TEST_DYNAMIC_ALLOC "Build FreeRTOS tests with OSAL_FREERTOS_DYNAMIC_ALLOC" OFF)

FetchContent_Declare(
    FreeRTOS_Kernel
    GIT_REPOSITORY https://github.com/FreeRTOS/FreeRTOS-Kernel.git
    GIT_TAG        V11.1.0
    GIT_SHALLOW    ON
)
FetchContent_MakeAvailable(FreeRTOS_Kernel)

# ---------------------------------------------------------------------------
# MicrOSAL — FreeRTOS backend
# ---------------------------------------------------------------------------
# Build the library directly here rather than calling add_subdirectory on the
# root CMakeLists.txt so we can inject the FreeRTOS definitions cleanly.
add_library(microsal STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/../../src/freertos/freertos_backend.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../../src/common/abi_guard.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../../src/common/osal_c.cpp
)

include(${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/microutil.cmake)

target_include_directories(microsal PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/../../include
)

target_compile_definitions(microsal PUBLIC
    OSAL_BACKEND_FREERTOS
    OSAL_CFG_TICK_TYPE_U32
    OSAL_CFG_NATIVE_TICK_BITS=32
)

if(OSAL_FREERTOS_TEST_DYNAMIC_ALLOC)
    target_compile_definitions(microsal PUBLIC OSAL_FREERTOS_DYNAMIC_ALLOC)
else()
    target_compile_definitions(microsal PRIVATE
        OSAL_FREERTOS_MAX_MUTEXES=32
        OSAL_FREERTOS_MAX_SEMAPHORES=32
    )
endif()

target_link_libraries(microsal PUBLIC freertos_kernel)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(microsal PRIVATE
        -Wall -Wextra -Wno-unused-parameter
        -fno-exceptions -fno-rtti
    )
    osal_target_enable_alignment_diagnostics(microsal)
endif()

# ---------------------------------------------------------------------------
# doctest (same version as the Linux/POSIX suite)
# ---------------------------------------------------------------------------
FetchContent_Declare(
    doctest
    GIT_REPOSITORY https://github.com/doctest/doctest.git
    GIT_TAG        v2.4.11
    GIT_SHALLOW    ON
)
FetchContent_MakeAvailable(doctest)

# ---------------------------------------------------------------------------
# Test executable
# ---------------------------------------------------------------------------
add_executable(test_freertos src/main.cpp src/portable_features.cpp)

target_include_directories(test_freertos PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}           # FreeRTOSConfig.h
    ${doctest_SOURCE_DIR}                 # gives <doctest/doctest.h>
)

target_compile_definitions(test_freertos PRIVATE
    OSAL_BACKEND_FREERTOS
    OSAL_CFG_TICK_TYPE_U32
    OSAL_CFG_NATIVE_TICK_BITS=32
    DOCTEST_CONFIG_NO_EXCEPTIONS_BUT_WITH_ALL_ASSERTS
)

if(OSAL_FREERTOS_TEST_DYNAMIC_ALLOC)
    target_compile_definitions(test_freertos PRIVATE OSAL_FREERTOS_DYNAMIC_ALLOC)
endif()

target_compile_features(test_freertos PRIVATE cxx_std_20)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_freertos PRIVATE
        -Wall -Wextra -Wno-unused-parameter
        -fno-exceptions -fno-rtti
    )
    osal_target_enable_alignment_diagnostics(test_freertos)
endif()

target_link_libraries(test_freertos PRIVATE microsal freertos_kernel pthread)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    # V11.1.0's POSIX event wait lacks cancellation cleanup for its mutex.
    target_compile_definitions(test_freertos PRIVATE OSAL_FREERTOS_POSIX_CANCEL_CLEANUP)
    target_link_options(test_freertos PRIVATE
        "LINKER:--wrap=pthread_cond_wait"
        "LINKER:--wrap=pthread_cond_timedwait"
    )
endif()

# ---------------------------------------------------------------------------
# CTest registration
# ---------------------------------------------------------------------------
enable_testing()
add_test(NAME test_freertos COMMAND test_freertos)
set_tests_properties(test_freertos PROPERTIES TIMEOUT 120)
