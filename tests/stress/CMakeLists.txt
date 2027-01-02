# SPDX-FileCopyrightText: 2026 James Baldwin
# SPDX-License-Identifier: Apache-2.0

add_executable(test_resource_stress resource_stress.cpp)
target_link_libraries(test_resource_stress PRIVATE microsal)
osal_target_enable_alignment_diagnostics(test_resource_stress)
add_test(NAME test_resource_stress COMMAND test_resource_stress)
set_tests_properties(test_resource_stress PROPERTIES LABELS stress TIMEOUT 60)
