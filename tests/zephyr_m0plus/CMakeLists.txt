# SPDX-FileCopyrightText: 2026 James Baldwin
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)

list(APPEND EXTRA_ZEPHYR_MODULES ${CMAKE_CURRENT_LIST_DIR}/../..)

# Merge the C++20 dialect choice after prj.conf so Zephyr's Kconfig choice is
# preserved in the generated .config.
list(APPEND EXTRA_CONF_FILE ${CMAKE_CURRENT_LIST_DIR}/cpp20.conf)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(microsal_zephyr_m0plus LANGUAGES CXX)

target_sources(app PRIVATE src/main.cpp)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(app PRIVATE -fno-exceptions -fno-rtti)
endif()
