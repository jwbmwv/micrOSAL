# SPDX-FileCopyrightText: 2026 James Baldwin
# SPDX-License-Identifier: Apache-2.0

# CMakeLists.txt — MicrOSAL
#
# Usage (standalone, non-Zephyr):
#
#   cmake -B build \
#         -DOSAL_BACKEND=LINUX \       # one of: FREERTOS ZEPHYR THREADX PX5 POSIX LINUX BAREMETAL VXWORKS NUTTX MICRIUM CHIBIOS EMBOS QNX RTEMS INTEGRITY CMSIS_RTOS CMSIS_RTOS2
#         -DCMAKE_BUILD_TYPE=Release
#   cmake --build build
#
# For RTOS backends (FreeRTOS, ThreadX, PX5) point to SDK headers:
#   cmake -B build \
#         -DOSAL_BACKEND=FREERTOS \
#         -DOSAL_RTOS_INCLUDE_DIR=/path/to/FreeRTOS-Kernel/include
#
# Usage (Zephyr):
#   Standard west build — CMakeLists.txt detects DEFINED CONFIG_MICRO_OSAL.
#
cmake_minimum_required(VERSION 3.16)

# ---------------------------------------------------------------------------
# Language standard
# ---------------------------------------------------------------------------
# Set the default before target creation while preserving an explicit newer standard.
if(NOT DEFINED CMAKE_CXX_STANDARD)
    set(CMAKE_CXX_STANDARD 20)
endif()
if(CMAKE_CXX_STANDARD LESS 20)
    message(FATAL_ERROR "MicrOSAL requires CMAKE_CXX_STANDARD=20 or newer.")
endif()
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS        OFF)

# ---------------------------------------------------------------------------
# Zephyr module path — must appear before project() when building with west
# ---------------------------------------------------------------------------
if(DEFINED CONFIG_MICRO_OSAL)
    # We are inside the Zephyr build system.
    find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
    project(microsal LANGUAGES CXX)

    zephyr_library()
    # Headers and ABI-affecting definitions are global so the application and
    # this library compile public headers with one configuration; otherwise the
    # ABI guard (correctly) fails to link.
    zephyr_include_directories(include)
    zephyr_compile_definitions(OSAL_BACKEND_ZEPHYR)
    if(DEFINED CONFIG_MICRO_OSAL_TICK_WIDTH_64 AND CONFIG_MICRO_OSAL_TICK_WIDTH_64)
        zephyr_compile_definitions(OSAL_CFG_TICK_TYPE_U64)
    else()
        zephyr_compile_definitions(OSAL_CFG_TICK_TYPE_U32)
    endif()
    if(DEFINED CONFIG_TIMEOUT_64BIT AND CONFIG_TIMEOUT_64BIT)
        zephyr_compile_definitions(OSAL_CFG_NATIVE_TICK_BITS=64)
    else()
        zephyr_compile_definitions(OSAL_CFG_NATIVE_TICK_BITS=32)
    endif()
    if(DEFINED CONFIG_MICRO_OSAL_STRICT_TICK_INFERENCE AND CONFIG_MICRO_OSAL_STRICT_TICK_INFERENCE)
        zephyr_compile_definitions(OSAL_STRICT_TICK_INFERENCE=1)
    else()
        zephyr_compile_definitions(OSAL_STRICT_TICK_INFERENCE=0)
    endif()
    if(CONFIG_MICRO_OSAL_DIAGNOSTICS_ON)
        zephyr_compile_definitions(OSAL_CFG_DIAGNOSTICS=1)
    elseif(CONFIG_MICRO_OSAL_DIAGNOSTICS_AUTO)
        zephyr_compile_definitions(OSAL_CFG_DIAGNOSTICS=2)
    else()
        zephyr_compile_definitions(OSAL_CFG_DIAGNOSTICS=0)
    endif()

    # Vendor backports can change k_condvar_wait without changing the version.
    # Recognize the two upstream implementations and otherwise keep the
    # backend's version fallback and explicit vendor override.
    set(condvar_source "${ZEPHYR_BASE}/kernel/condvar.c")
    if(EXISTS "${condvar_source}")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${condvar_source}")
        file(READ "${condvar_source}" condvar_code)
        string(REGEX REPLACE "[ \t\r\n]" "" condvar_code "${condvar_code}")
        string(REGEX REPLACE "/[*]([^*]|[*]+[^*/])*[*]+/" "" condvar_code "${condvar_code}")
        if(condvar_code MATCHES "ret=z_pend_curr[(][^;]*;if[(]ret==0[)][{]k_mutex_lock[(]mutex,K_FOREVER[)]")
            zephyr_library_compile_definitions(OSAL_ZEPHYR_NEEDS_TIMEOUT_RELOCK=1)
        elseif(condvar_code MATCHES "ret=z_pend_curr[(][^;]*;([(]void[)])?k_mutex_lock[(]mutex,K_FOREVER[)]")
            zephyr_library_compile_definitions(OSAL_ZEPHYR_NEEDS_TIMEOUT_RELOCK=0)
        endif()
    endif()

    zephyr_library_sources(
        src/zephyr/zephyr_backend.cpp
        src/common/abi_guard.cpp
        src/common/osal_c.cpp
    )
    return()
endif()

# ---------------------------------------------------------------------------
# Standalone cmake project
# ---------------------------------------------------------------------------
project(microsal
    VERSION 1.0.0
    LANGUAGES C CXX)

include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_version.cmake)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/include/microsal/version.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Doxyfile")
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/osal_diagnostics.cmake)

# ---------------------------------------------------------------------------
# Options
# ---------------------------------------------------------------------------
set(OSAL_BACKEND "LINUX" CACHE STRING
    "OSAL backend to compile: FREERTOS ZEPHYR THREADX PX5 POSIX LINUX BAREMETAL VXWORKS NUTTX MICRIUM CHIBIOS EMBOS QNX RTEMS INTEGRITY CMSIS_RTOS CMSIS_RTOS2")

set_property(CACHE OSAL_BACKEND PROPERTY STRINGS
    FREERTOS ZEPHYR THREADX PX5 POSIX LINUX BAREMETAL VXWORKS NUTTX MICRIUM CHIBIOS EMBOS QNX RTEMS INTEGRITY CMSIS_RTOS CMSIS_RTOS2)

if(DEFINED OSAL_BUILD_TESTS AND NOT DEFINED MICROSAL_BUILD_TESTS)
    set(MICROSAL_BUILD_TESTS "${OSAL_BUILD_TESTS}" CACHE BOOL "Build option")
endif()
option(MICROSAL_BUILD_TESTS     "Build OSAL unit tests"    OFF)
if(DEFINED OSAL_BUILD_EXAMPLES AND NOT DEFINED MICROSAL_BUILD_EXAMPLES)
    set(MICROSAL_BUILD_EXAMPLES "${OSAL_BUILD_EXAMPLES}" CACHE BOOL "Build option")
endif()
option(MICROSAL_BUILD_EXAMPLES  "Build OSAL examples"      OFF)
if(DEFINED OSAL_BUILD_STRESS_TESTS AND NOT DEFINED MICROSAL_BUILD_STRESS_TESTS)
    set(MICROSAL_BUILD_STRESS_TESTS "${OSAL_BUILD_STRESS_TESTS}" CACHE BOOL "Build option")
endif()
option(MICROSAL_BUILD_STRESS_TESTS "Build Linux resource stress tests" OFF)
if(DEFINED OSAL_BUILD_BENCHMARKS AND NOT DEFINED MICROSAL_BUILD_BENCHMARKS)
    set(MICROSAL_BUILD_BENCHMARKS "${OSAL_BUILD_BENCHMARKS}" CACHE BOOL "Build option")
endif()
option(MICROSAL_BUILD_BENCHMARKS "Build Linux microbenchmarks" OFF)
option(OSAL_REQUIRE_STD_EXPECTED
    "Require std::expected adapters in the selected compiler/standard-library configuration"
    OFF)
if(OSAL_REQUIRE_STD_EXPECTED)
    include(CheckCXXSourceCompiles)
    # Language and standard-library flags may change when reconfiguring an existing build.
    unset(OSAL_STD_EXPECTED_AVAILABLE CACHE)
    check_cxx_source_compiles("
        #include <version>
        #if !defined(__cpp_lib_expected) || __cpp_lib_expected < 202202L
        #error MicrOSAL validation requires __cpp_lib_expected >= 202202L
        #endif
        #include <expected>
        int main() {
            std::expected<void, int> status{};
            return status.has_value() ? 0 : 1;
        }" OSAL_STD_EXPECTED_AVAILABLE)
    if(NOT OSAL_STD_EXPECTED_AVAILABLE)
        message(FATAL_ERROR
            "OSAL_REQUIRE_STD_EXPECTED requires __cpp_lib_expected >= 202202L. "
            "Select a supporting compiler, standard library, and CMAKE_CXX_STANDARD (23 or newer).")
    endif()
endif()
set(OSAL_TICK_WIDTH "32" CACHE STRING "OSAL tick width: 16, 32, or 64")
set_property(CACHE OSAL_TICK_WIDTH PROPERTY STRINGS 16 32 64)
set(OSAL_NATIVE_TICK_BITS "AUTO" CACHE STRING
    "Native backend tick width for compatibility checks: AUTO, 16, 32, or 64")
set_property(CACHE OSAL_NATIVE_TICK_BITS PROPERTY STRINGS AUTO 16 32 64)
set(OSAL_FREERTOS_TICK_BITS "AUTO" CACHE STRING
    "FreeRTOS native tick width hint when OSAL_NATIVE_TICK_BITS=AUTO: AUTO, 16, 32, or 64")
set_property(CACHE OSAL_FREERTOS_TICK_BITS PROPERTY STRINGS AUTO 16 32 64)
option(OSAL_ZEPHYR_TIMEOUT_64BIT
    "Zephyr native timeout width hint for standalone builds (ON=64-bit, OFF=32-bit)"
    OFF)
option(OSAL_STRICT_TICK_INFERENCE
    "Treat ambiguous AUTO native tick inference as a CMake error instead of warning"
    OFF)
set(OSAL_DIAGNOSTICS "OFF" CACHE STRING "Diagnostics counters: AUTO, ON, or OFF")
set_property(CACHE OSAL_DIAGNOSTICS PROPERTY STRINGS AUTO ON OFF)
if(NOT OSAL_DIAGNOSTICS MATCHES "^(AUTO|ON|OFF)$")
    message(FATAL_ERROR "Invalid OSAL_DIAGNOSTICS='${OSAL_DIAGNOSTICS}'. Use AUTO, ON, or OFF.")
endif()

# ---------------------------------------------------------------------------
# Backend source mapping
# ---------------------------------------------------------------------------
string(TOUPPER "${OSAL_BACKEND}" _OSAL_BACKEND_UPPER)

if(_OSAL_BACKEND_UPPER STREQUAL "FREERTOS")
    set(OSAL_BACKEND_SRC src/freertos/freertos_backend.cpp)
    set(OSAL_BACKEND_MACRO OSAL_BACKEND_FREERTOS)
elseif(_OSAL_BACKEND_UPPER STREQUAL "ZEPHYR")
    set(OSAL_BACKEND_SRC src/zephyr/zephyr_backend.cpp)
    set(OSAL_BACKEND_MACRO OSAL_BACKEND_ZEPHYR)
elseif(_OSAL_BACKEND_UPPER STREQUAL "THREADX")
    set(OSAL_BACKEND_SRC src/threadx/threadx_backend.cpp)
    set(OSAL_BACKEND_MACRO OSAL_BACKEND_THREADX)
elseif(_OSAL_BACKEND_UPPER STREQUAL "PX5")
    set(OSAL_BACKEND_SRC src/px5/px5_backend.cpp)
    set(OSAL_BACKEND_MACRO OSAL_BACKEND_PX5)
elseif(_OSAL_BACKEND_UPPER STREQUAL "POSIX")
    set(OSAL_BACKEND_SRC src/posix/posix_backend.cpp)
    set(OSAL_BACKEND_MACRO OSAL_BACKEND_POSIX)
elseif(_OSAL_BACKEND_UPPER STREQUAL "LINUX")
    set(OSAL_BACKEND_SRC src/linux/linux_backend.cpp)
    set(OSAL_BACKEND_MACRO OSAL_BACKEND_LINUX)
elseif(_OSAL_BACKEND_UPPER STREQUAL "BAREMETAL")
    set(OSAL_BACKEND_SRC src/bare_metal/bare_metal_backend.cpp)
    set(OSAL_BACKEND_MACRO OSAL_BACKEND_BAREMETAL)
elseif(_OSAL_BACKEND_UPPER STREQUAL "VXWORKS")
    set(OSAL_BACKEND_SRC src/vxworks/vxworks_backend.cpp)
    set(OSAL_BACKEND_MACRO OSAL_BACKEND_VXWORKS)
elseif(_OSAL_BACKEND_UPPER STREQUAL "NUTTX")
    set(OSAL_BACKEND_SRC src/nuttx/nuttx_backend.cpp)
    set(OSAL_BACKEND_MACRO OSAL_BACKEND_NUTTX)
elseif(_OSAL_BACKEND_UPPER STREQUAL "MICRIUM")
    set(OSAL_BACKEND_SRC src/micrium/micrium_backend.cpp)
    set(OSAL_BACKEND_MACRO OSAL_BACKEND_MICRIUM)
elseif(_OSAL_BACKEND_UPPER STREQUAL "CHIBIOS")
    set(OSAL_BACKEND_SRC src/chibios/chibios_backend.cpp)
    set(OSAL_BACKEND_MACRO OSAL_BACKEND_CHIBIOS)
elseif(_OSAL_BACKEND_UPPER STREQUAL "EMBOS")
    set(OSAL_BACKEND_SRC src/embos/embos_backend.cpp)
    set(OSAL_BACKEND_MACRO OSAL_BACKEND_EMBOS)
elseif(_OSAL_BACKEND_UPPER STREQUAL "QNX")
    set(OSAL_BACKEND_SRC src/qnx/qnx_backend.cpp)
    set(OSAL_BACKEND_MACRO OSAL_BACKEND_QNX)
elseif(_OSAL_BACKEND_UPPER STREQUAL "RTEMS")
    set(OSAL_BACKEND_SRC src/rtems/rtems_backend.cpp)
    set(OSAL_BACKEND_MACRO OSAL_BACKEND_RTEMS)
elseif(_OSAL_BACKEND_UPPER STREQUAL "INTEGRITY")
    set(OSAL_BACKEND_SRC src/integrity/integrity_backend.cpp)
    set(OSAL_BACKEND_MACRO OSAL_BACKEND_INTEGRITY)
elseif(_OSAL_BACKEND_UPPER STREQUAL "CMSIS_RTOS")
    set(OSAL_BACKEND_SRC src/cmsis_rtos/cmsis_rtos_backend.cpp)
    set(OSAL_BACKEND_MACRO OSAL_BACKEND_CMSIS_RTOS)
elseif(_OSAL_BACKEND_UPPER STREQUAL "CMSIS_RTOS2")
    set(OSAL_BACKEND_SRC src/cmsis_rtos2/cmsis_rtos2_backend.cpp)
    set(OSAL_BACKEND_MACRO OSAL_BACKEND_CMSIS_RTOS2)
else()
    message(FATAL_ERROR
        "Unknown OSAL_BACKEND '${OSAL_BACKEND}'. "
        "Choose one of: FREERTOS ZEPHYR THREADX PX5 POSIX LINUX BAREMETAL VXWORKS NUTTX MICRIUM CHIBIOS EMBOS QNX RTEMS INTEGRITY CMSIS_RTOS CMSIS_RTOS2")
endif()

message(STATUS "OSAL backend: ${_OSAL_BACKEND_UPPER} (${OSAL_BACKEND_MACRO})")

# ---------------------------------------------------------------------------
# Library target
# ---------------------------------------------------------------------------
add_library(microsal STATIC ${OSAL_BACKEND_SRC} src/common/abi_guard.cpp src/common/osal_c.cpp)

include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/microutil.cmake)
option(OSAL_SPLIT_SECTIONS "Place each function and data object in a separate section for linker garbage collection" OFF)
if(OSAL_SPLIT_SECTIONS)
    target_compile_options(microsal PRIVATE -ffunction-sections -fdata-sections)
endif()

target_include_directories(microsal
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

target_compile_definitions(microsal
    PUBLIC
        ${OSAL_BACKEND_MACRO}
)

if(OSAL_DIAGNOSTICS STREQUAL "ON")
    target_compile_definitions(microsal PUBLIC OSAL_CFG_DIAGNOSTICS=1)
elseif(OSAL_DIAGNOSTICS STREQUAL "AUTO")
    target_compile_definitions(microsal PUBLIC OSAL_CFG_DIAGNOSTICS=2)
else()
    target_compile_definitions(microsal PUBLIC OSAL_CFG_DIAGNOSTICS=0)
endif()

if(OSAL_TICK_WIDTH STREQUAL "64")
    target_compile_definitions(microsal PUBLIC OSAL_CFG_TICK_TYPE_U64)
elseif(OSAL_TICK_WIDTH STREQUAL "16")
    target_compile_definitions(microsal PUBLIC OSAL_CFG_TICK_TYPE_U16)
elseif(OSAL_TICK_WIDTH STREQUAL "32")
    target_compile_definitions(microsal PUBLIC OSAL_CFG_TICK_TYPE_U32)
else()
    message(FATAL_ERROR "Invalid OSAL_TICK_WIDTH='${OSAL_TICK_WIDTH}'. Use 16, 32, or 64.")
endif()

if(OSAL_NATIVE_TICK_BITS STREQUAL "AUTO")
    if(_OSAL_BACKEND_UPPER MATCHES "LINUX|POSIX|NUTTX|QNX|RTEMS|INTEGRITY")
        # POSIX-family uses absolute-time APIs with 64-bit time domain.
        set(_OSAL_NATIVE_TICK_BITS "64")
    elseif(_OSAL_BACKEND_UPPER STREQUAL "FREERTOS")
        # FreeRTOS tick width is configuration-dependent.
        if(OSAL_FREERTOS_TICK_BITS STREQUAL "AUTO")
            set(_OSAL_NATIVE_TICK_BITS "32")
            if(OSAL_STRICT_TICK_INFERENCE)
                message(FATAL_ERROR
                    "OSAL_NATIVE_TICK_BITS=AUTO and backend=FREERTOS is ambiguous. "
                    "Set -DOSAL_FREERTOS_TICK_BITS=16/32/64 to match your FreeRTOS configuration "
                    "(for example configUSE_16_BIT_TICKS or configTICK_TYPE_WIDTH_IN_BITS), "
                    "or disable OSAL_STRICT_TICK_INFERENCE.")
            else()
                message(WARNING
                    "OSAL_NATIVE_TICK_BITS=AUTO and backend=FREERTOS: defaulting native tick width to 32. "
                    "Set -DOSAL_FREERTOS_TICK_BITS=16/32/64 to match your FreeRTOS configuration "
                    "(for example configUSE_16_BIT_TICKS or configTICK_TYPE_WIDTH_IN_BITS).")
            endif()
        else()
            set(_OSAL_NATIVE_TICK_BITS "${OSAL_FREERTOS_TICK_BITS}")
        endif()
    elseif(_OSAL_BACKEND_UPPER STREQUAL "ZEPHYR")
        # In standalone mode we don't have CONFIG_TIMEOUT_64BIT from west/Kconfig.
        if(OSAL_ZEPHYR_TIMEOUT_64BIT)
            set(_OSAL_NATIVE_TICK_BITS "64")
        else()
            set(_OSAL_NATIVE_TICK_BITS "32")
        endif()
    else()
        # Most remaining RTOS wrappers expose 32-bit tick APIs.
        set(_OSAL_NATIVE_TICK_BITS "32")
    endif()
else()
    set(_OSAL_NATIVE_TICK_BITS "${OSAL_NATIVE_TICK_BITS}")
endif()

if(NOT _OSAL_NATIVE_TICK_BITS MATCHES "^(16|32|64)$")
    message(FATAL_ERROR "Invalid OSAL_NATIVE_TICK_BITS='${OSAL_NATIVE_TICK_BITS}'. Use AUTO, 16, 32, or 64.")
endif()

if(NOT OSAL_FREERTOS_TICK_BITS MATCHES "^(AUTO|16|32|64)$")
    message(FATAL_ERROR "Invalid OSAL_FREERTOS_TICK_BITS='${OSAL_FREERTOS_TICK_BITS}'. Use AUTO, 16, 32, or 64.")
endif()

target_compile_definitions(microsal PUBLIC OSAL_CFG_NATIVE_TICK_BITS=${_OSAL_NATIVE_TICK_BITS})
message(STATUS "OSAL native tick bits: ${_OSAL_NATIVE_TICK_BITS}")

target_compile_features(microsal PUBLIC cxx_std_20)

if(_OSAL_BACKEND_UPPER STREQUAL "BAREMETAL" AND MICROSAL_BUILD_TESTS)
    target_compile_definitions(microsal PUBLIC
        OSAL_BM_TEST_SELF_TICK
    )
    target_compile_definitions(microsal PRIVATE
        OSAL_BAREMETAL_MAX_TASKS=16
        OSAL_BM_MAX_MUTEXES=64
        OSAL_BM_MAX_SEMS=256
        OSAL_BM_MAX_QUEUES=16
        OSAL_BM_MAX_TIMERS=16
        OSAL_EMULATED_CONDVAR_POOL_SIZE=16
        OSAL_EMULATED_RWLOCK_POOL_SIZE=16
        OSAL_EMULATED_EVENT_FLAGS_POOL_SIZE=16
        OSAL_EMULATED_WQ_POOL_SIZE=16
    )
endif()

# Enable more warnings in development.
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(microsal PRIVATE
        -Wall -Wextra -Wpedantic
        -Wshadow -Wno-unused-parameter
        -fno-exceptions -fno-rtti
    )
    osal_target_enable_alignment_diagnostics(microsal)
endif()

# POSIX-family backends require pthread.
if(_OSAL_BACKEND_UPPER MATCHES "POSIX|LINUX|NUTTX|QNX|RTEMS|INTEGRITY")
    find_package(Threads REQUIRED)
    target_link_libraries(microsal PUBLIC Threads::Threads)
    if(_OSAL_BACKEND_UPPER MATCHES "LINUX|QNX")
        target_link_libraries(microsal PUBLIC rt) # for timer_create
    endif()
endif()

# ---------------------------------------------------------------------------
# RTOS SDK include path (FreeRTOS, ThreadX, PX5)
# ---------------------------------------------------------------------------
# Backends like Zephyr, POSIX, Linux, and bare-metal pick up their headers
# from the system or Zephyr build, so this is only needed for RTOSes whose
# SDK lives outside the standard search path.
#
# Usage:
#   cmake -B build -DOSAL_BACKEND=FREERTOS \
#         -DOSAL_RTOS_INCLUDE_DIR=/path/to/FreeRTOS-Kernel/include
#
# Multiple directories can also be supplied via a semicolon-separated list:
#   -DOSAL_RTOS_INCLUDE_DIR="/path/to/FreeRTOS/include;/path/to/FreeRTOS/portable/GCC/ARM_CM4F"
if(_OSAL_BACKEND_UPPER MATCHES "FREERTOS|THREADX|PX5|VXWORKS|MICRIUM|CHIBIOS|EMBOS|CMSIS_RTOS|CMSIS_RTOS2")
    set(OSAL_RTOS_INCLUDE_DIR "" CACHE PATH
        "Path(s) to RTOS SDK headers (FreeRTOS, ThreadX, PX5, VxWorks, Micrium, ChibiOS, embOS). Semicolon-separated.")

    if(OSAL_RTOS_INCLUDE_DIR)
        if(_OSAL_BACKEND_UPPER STREQUAL "FREERTOS")
            # Consumers evaluate the same FreeRTOSConfig.h traits as the library.
            target_include_directories(microsal PUBLIC "$<BUILD_INTERFACE:${OSAL_RTOS_INCLUDE_DIR}>")
        else()
            target_include_directories(microsal PRIVATE ${OSAL_RTOS_INCLUDE_DIR})
        endif()
        message(STATUS "OSAL RTOS include: ${OSAL_RTOS_INCLUDE_DIR}")
    else()
        message(WARNING
            "OSAL_RTOS_INCLUDE_DIR is not set. "
            "The ${_OSAL_BACKEND_UPPER} backend requires RTOS SDK headers on the include path. "
            "Set -DOSAL_RTOS_INCLUDE_DIR=/path/to/sdk/include or ensure the headers are "
            "reachable via your toolchain's default search paths.")
    endif()
endif()

# FreeRTOS: the caller may also need to link the FreeRTOS kernel library.
# Expected usage: target_link_libraries(myapp microsal freertos_kernel)

# ---------------------------------------------------------------------------
# Alias for find_package consumers
# ---------------------------------------------------------------------------
add_library(microsal::microsal ALIAS microsal)
add_library(MicrOSAL::OSAL ALIAS microsal)
set_target_properties(microsal PROPERTIES EXPORT_NAME OSAL)

# ---------------------------------------------------------------------------
# Install rules
# ---------------------------------------------------------------------------
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
set(MICROSAL_NEEDS_THREADS OFF)
if(_OSAL_BACKEND_UPPER MATCHES "^(POSIX|LINUX|NUTTX|QNX|RTEMS|INTEGRITY)$")
    set(MICROSAL_NEEDS_THREADS ON)
endif()
configure_package_config_file(
    cmake/microsal-config.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/microsal-config.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/microsal
)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/microsal-config-version.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)

install(TARGETS microsal
    EXPORT  microsal-config
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

install(DIRECTORY include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

install(FILES LICENSE NOTICE
    DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/microsal
)

install(EXPORT microsal-config
    FILE microsal-targets.cmake
    NAMESPACE  MicrOSAL::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/microsal
)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/microsal-config.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/microsal-config-version.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/microsal
)

# ---------------------------------------------------------------------------
# Optional sub-projects
# ---------------------------------------------------------------------------
if(MICROSAL_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

if(MICROSAL_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()

if(MICROSAL_BUILD_BENCHMARKS)
    if(NOT _OSAL_BACKEND_UPPER STREQUAL "LINUX")
        message(FATAL_ERROR "MICROSAL_BUILD_BENCHMARKS is currently supported only with OSAL_BACKEND=LINUX.")
    endif()
    add_subdirectory(benchmarks)
endif()
