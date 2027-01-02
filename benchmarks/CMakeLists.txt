# SPDX-FileCopyrightText: 2026 James Baldwin
# SPDX-License-Identifier: Apache-2.0

add_executable(microsal_benchmarks osal_benchmarks.cpp)
target_link_libraries(microsal_benchmarks PRIVATE microsal)

add_executable(microsal_contention contention.cpp)
target_link_libraries(microsal_contention PRIVATE microsal)

add_executable(microsal_lifecycle lifecycle.cpp)
target_link_libraries(microsal_lifecycle PRIVATE microsal)
