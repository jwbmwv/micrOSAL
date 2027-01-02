# SPDX-FileCopyrightText: 2026 James Baldwin
# SPDX-License-Identifier: Apache-2.0

if(NOT DEFINED CXX OR NOT DEFINED INCLUDE_DIR OR NOT DEFINED LIBRARY OR NOT DEFINED TICK_WIDTH OR
   NOT DEFINED NATIVE_TICK_BITS OR NOT DEFINED DIAGNOSTICS)
    message(FATAL_ERROR "ABI guard test is missing required configuration.")
endif()

# Probes must use the library's compile/link flags (for example sanitizer runtimes).
separate_arguments(probe_cxx_flags UNIX_COMMAND "${CXX_FLAGS}")
separate_arguments(probe_linker_flags UNIX_COMMAND "${LINKER_FLAGS}")

file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/abi_guard")
set(source "${CMAKE_CURRENT_LIST_DIR}/abi_guard_probe.cpp")
set(output_dir "${CMAKE_CURRENT_BINARY_DIR}/abi_guard")
set(core_guard_symbol "[^_]abi_guard[<I]")
set(message_guard_symbol "message_buffer_abi_guard[<I]")

# Pick mismatches that still compile: tick_t storage must fit the native width.
set(tick_mismatches)
foreach(width 16 32 64)
    if(NOT width EQUAL TICK_WIDTH AND width LESS_EQUAL NATIVE_TICK_BITS)
        list(APPEND tick_mismatches ${width})
    endif()
endforeach()
set(native_tick_mismatches)
foreach(width 16 32 64)
    if(NOT width EQUAL NATIVE_TICK_BITS AND width GREATER_EQUAL TICK_WIDTH)
        list(APPEND native_tick_mismatches ${width})
    endif()
endforeach()
if(DIAGNOSTICS STREQUAL "OFF")
    set(diagnostics_value 0)
    set(other_diagnostics 1)
elseif(DIAGNOSTICS STREQUAL "ON")
    set(diagnostics_value 1)
    set(other_diagnostics 0)
else()
    set(diagnostics_value 2)
    set(other_diagnostics 0)
endif()

set(base_definitions -DOSAL_BACKEND_LINUX)
if(TICK_WIDTH STREQUAL "16")
    list(APPEND base_definitions -DOSAL_CFG_TICK_TYPE_U16)
elseif(TICK_WIDTH STREQUAL "64")
    list(APPEND base_definitions -DOSAL_CFG_TICK_TYPE_U64)
else()
    list(APPEND base_definitions -DOSAL_CFG_TICK_TYPE_U32)
endif()
list(APPEND base_definitions "-DOSAL_CFG_NATIVE_TICK_BITS=${NATIVE_TICK_BITS}")
list(APPEND base_definitions "-DOSAL_CFG_DIAGNOSTICS=${diagnostics_value}")

function(compile_probe label)
    execute_process(
        COMMAND "${CXX}" ${probe_cxx_flags} -std=c++20 -ffunction-sections -fdata-sections "-I${INCLUDE_DIR}" "-I${UTIL_INCLUDE}"
                ${base_definitions} ${ARGN} -c "${source}" -o "${output_dir}/${label}.o"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE stdout
        ERROR_VARIABLE stderr
    )
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "ABI probe '${label}' failed to compile:\n${stdout}${stderr}")
    endif()
endfunction()

function(link_probe label result_var output_var)
    execute_process(
        COMMAND "${CXX}" ${probe_linker_flags} ${ARGN} "${LIBRARY}" -Wl,--gc-sections -pthread -o "${output_dir}/${label}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE stdout
        ERROR_VARIABLE stderr
    )
    set(${result_var} "${result}" PARENT_SCOPE)
    set(${output_var} "${stdout}${stderr}" PARENT_SCOPE)
endfunction()

compile_probe(matching)
link_probe(matching result output "${output_dir}/matching.o")
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Matching ABI configuration failed to link:\n${output}")
endif()
message(STATUS "Matching ABI configuration linked.")

compile_probe(other-minor -DOSAL_ABI_PROBE_OTHER_MINOR)
link_probe(other-minor result output "${output_dir}/other-minor.o")
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Same-major consumer failed to link:\n${output}")
endif()

# Link the matching object first so its guard reference cannot hide the
# mismatched translation unit's reference.
function(expect_abi_link_failure label guard_symbol)
    compile_probe("${label}" -DOSAL_ABI_GUARD_PROBE_NO_MAIN ${ARGN})
    link_probe("${label}" result output "${output_dir}/matching.o" "${output_dir}/${label}.o")
    if(result EQUAL 0)
        message(FATAL_ERROR "ABI mismatch '${label}' unexpectedly linked.")
    endif()
    if(NOT output MATCHES "undefined (reference to|symbol)[^\n]*${guard_symbol}")
        message(FATAL_ERROR "ABI mismatch '${label}' failed for an unexpected reason:\n${output}")
    endif()
    message(STATUS "ABI mismatch '${label}' rejected by link guard.")
endfunction()

foreach(width IN LISTS tick_mismatches)
    expect_abi_link_failure("tick-width-${width}" "${core_guard_symbol}" -UOSAL_CFG_TICK_TYPE_U16
                            -UOSAL_CFG_TICK_TYPE_U32 -UOSAL_CFG_TICK_TYPE_U64 "-DOSAL_CFG_TICK_TYPE_U${width}")
endforeach()
foreach(width IN LISTS native_tick_mismatches)
    expect_abi_link_failure("native-tick-width-${width}" "${core_guard_symbol}" -UOSAL_CFG_NATIVE_TICK_BITS
                            "-DOSAL_CFG_NATIVE_TICK_BITS=${width}")
endforeach()
expect_abi_link_failure("other-major" "${core_guard_symbol}" -DOSAL_ABI_PROBE_OTHER_MAJOR)
expect_abi_link_failure("native-tick-width-undefined" "${core_guard_symbol}" -UOSAL_CFG_NATIVE_TICK_BITS)
expect_abi_link_failure("diagnostics-mode" "${core_guard_symbol}" -UOSAL_CFG_DIAGNOSTICS
                        "-DOSAL_CFG_DIAGNOSTICS=${other_diagnostics}")
# Omitting the diagnostics macro selects the same configuration as OFF.
if(DIAGNOSTICS STREQUAL "OFF")
    compile_probe(diagnostics-undefined -UOSAL_CFG_DIAGNOSTICS)
    link_probe(diagnostics-undefined result output "${output_dir}/diagnostics-undefined.o")
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Consumer without OSAL_CFG_DIAGNOSTICS failed to link with OFF:\n${output}")
    endif()
    message(STATUS "Undefined diagnostics mode linked as OFF.")
else()
    expect_abi_link_failure("diagnostics-undefined" "${core_guard_symbol}" -UOSAL_CFG_DIAGNOSTICS)
endif()
expect_abi_link_failure("message-length-type" "${message_guard_symbol}"
                        "-DOSAL_MESSAGE_BUFFER_LENGTH_TYPE=std::uint32_t")
