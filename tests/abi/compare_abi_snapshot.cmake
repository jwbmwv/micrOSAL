# SPDX-FileCopyrightText: 2026 James Baldwin
# SPDX-License-Identifier: Apache-2.0

if(NOT DEFINED EXECUTABLE OR NOT DEFINED BASELINE)
    message(FATAL_ERROR "ABI snapshot test is missing its executable or baseline.")
endif()

execute_process(
    COMMAND "${EXECUTABLE}"
    RESULT_VARIABLE status
    OUTPUT_VARIABLE actual
    ERROR_VARIABLE error_output
)
if(NOT status EQUAL 0)
    message(FATAL_ERROR "ABI snapshot failed (${status}):\n${error_output}")
endif()

file(READ "${BASELINE}" expected)
if(NOT actual STREQUAL expected)
    message(FATAL_ERROR "Public ABI differs from ${BASELINE}.\nExpected:\n${expected}\nActual:\n${actual}")
endif()
