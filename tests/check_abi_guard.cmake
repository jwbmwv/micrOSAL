# SPDX-License-Identifier: Apache-2.0
if(NOT DEFINED CXX OR NOT DEFINED INCLUDE_DIR OR NOT DEFINED LIBRARY OR NOT DEFINED TICK_WIDTH OR
   NOT DEFINED NATIVE_TICK_BITS OR NOT DEFINED DIAGNOSTICS)
    message(FATAL_ERROR "ABI guard test is missing required configuration.")
endif()

file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/abi_guard")
set(source "${CMAKE_CURRENT_LIST_DIR}/abi_guard_probe.cpp")
set(output_dir "${CMAKE_CURRENT_BINARY_DIR}/abi_guard")

if(TICK_WIDTH STREQUAL "16")
    set(other_tick_width 32)
else()
    set(other_tick_width 16)
endif()
if(NATIVE_TICK_BITS STREQUAL "64")
    set(other_native_tick_bits 32)
else()
    set(other_native_tick_bits 64)
endif()
if(DIAGNOSTICS STREQUAL "OFF")
    set(diagnostics_value 0)
    set(other_diagnostics 1)
elseif(DIAGNOSTICS STREQUAL "ON")
    set(diagnostics_value 1)
    set(other_diagnostics 0)
else()
    set(diagnostics_value AUTO)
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
if(NOT diagnostics_value STREQUAL "AUTO")
    list(APPEND base_definitions "-DOSAL_CFG_DIAGNOSTICS=${diagnostics_value}")
endif()

function(expect_abi_link_failure label)
    set(output "${output_dir}/${label}")
    execute_process(
        COMMAND "${CXX}" -std=c++20 -ffunction-sections -fdata-sections "-I${INCLUDE_DIR}"
                ${base_definitions} ${ARGN} "${source}" "${LIBRARY}" -Wl,--gc-sections -pthread -o "${output}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE stdout
        ERROR_VARIABLE stderr
    )
    if(result EQUAL 0)
        message(FATAL_ERROR "ABI mismatch '${label}' unexpectedly linked.")
    endif()
    if(NOT "${stdout}${stderr}" MATCHES "abi_guard")
        message(FATAL_ERROR "ABI mismatch '${label}' failed for an unexpected reason:\n${stdout}${stderr}")
    endif()
    message(STATUS "ABI mismatch '${label}' rejected by link guard.")
endfunction()

if(other_tick_width EQUAL 16)
    set(tick_override -UOSAL_CFG_TICK_TYPE_U16 -UOSAL_CFG_TICK_TYPE_U32 -UOSAL_CFG_TICK_TYPE_U64
                      -DOSAL_CFG_TICK_TYPE_U16)
else()
    set(tick_override -UOSAL_CFG_TICK_TYPE_U16 -UOSAL_CFG_TICK_TYPE_U32 -UOSAL_CFG_TICK_TYPE_U64
                      -DOSAL_CFG_TICK_TYPE_U32)
endif()
expect_abi_link_failure("tick-width" ${tick_override})
expect_abi_link_failure("native-tick-width" "-DOSAL_CFG_NATIVE_TICK_BITS=${other_native_tick_bits}")
expect_abi_link_failure("diagnostics-mode" "-UOSAL_CFG_DIAGNOSTICS"
                        "-DOSAL_CFG_DIAGNOSTICS=${other_diagnostics}")
expect_abi_link_failure("message-length-type" "-DOSAL_MESSAGE_BUFFER_LENGTH_TYPE=std::uint32_t")
