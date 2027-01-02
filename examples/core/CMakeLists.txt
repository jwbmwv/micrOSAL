# SPDX-FileCopyrightText: 2026 James Baldwin
# SPDX-License-Identifier: Apache-2.0

foreach(example producer_consumer periodic_worker graceful_shutdown)
    add_executable(example_${example} ${example}.cpp)
    target_link_libraries(example_${example} PRIVATE microsal)
    osal_target_enable_alignment_diagnostics(example_${example})
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(example_${example} PRIVATE -Wall -Wextra -Wpedantic -fno-exceptions -fno-rtti)
    endif()
endforeach()
