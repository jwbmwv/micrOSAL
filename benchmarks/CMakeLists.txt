# SPDX-License-Identifier: Apache-2.0
add_executable(microsal_benchmarks osal_benchmarks.cpp)
target_link_libraries(microsal_benchmarks PRIVATE microsal)
