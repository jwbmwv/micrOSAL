# SPDX-FileCopyrightText: 2026 James Baldwin
# SPDX-License-Identifier: Apache-2.0

# tests/CMakeLists.txt — MicrOSAL test suite
#
# Test framework: doctest (header-only, no-exceptions compatible)
# Fetched automatically via FetchContent.

include(FetchContent)

FetchContent_Declare(
    doctest
    GIT_REPOSITORY https://github.com/doctest/doctest.git
    GIT_TAG        v2.4.11
)
FetchContent_MakeAvailable(doctest)

# ---------------------------------------------------------------------------
# Helper: register one test source as a CTest target
# ---------------------------------------------------------------------------
function(osal_add_test name source)
    add_executable(${name} ${source})
    target_link_libraries(${name} PRIVATE microsal doctest::doctest)
    target_compile_definitions(${name} PRIVATE
        DOCTEST_CONFIG_NO_EXCEPTIONS_BUT_WITH_ALL_ASSERTS
    )
    osal_target_enable_alignment_diagnostics(${name})
    # Re-enable RTTI for test harness (doctest uses typeid internally)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${name} PRIVATE -fno-exceptions)
    endif()
    add_test(NAME ${name} COMMAND ${name})
endfunction()

# ---------------------------------------------------------------------------
# Test targets
# ---------------------------------------------------------------------------
osal_add_test(test_clock        test_clock.cpp)
osal_add_test(test_mutex        test_mutex.cpp)
osal_add_test(test_semaphore    test_semaphore.cpp)
osal_add_test(test_queue        test_queue.cpp)
osal_add_test(test_mailbox      test_mailbox.cpp)
osal_add_test(test_thread       test_thread.cpp)
osal_add_test(test_timer        test_timer.cpp)
osal_add_test(test_event_flags  test_event_flags.cpp)
osal_add_test(test_wait_set     test_wait_set.cpp)
osal_add_test(test_result       test_result.cpp)
osal_add_test(test_capability_extensions test_capability_extensions.cpp)
osal_add_test(test_condvar      test_condvar.cpp)
osal_add_test(test_work_queue   test_work_queue.cpp)
osal_add_test(test_delayable_work test_delayable_work.cpp)
osal_add_test(test_notification   test_notification.cpp)
osal_add_test(test_object_wait_set test_object_wait_set.cpp)
osal_add_test(test_integration  test_integration.cpp)
osal_add_test(test_stream_buffer         test_stream_buffer.cpp)
osal_add_test(test_message_buffer        test_message_buffer.cpp)
osal_add_test(test_rwlock                test_rwlock.cpp)
osal_add_test(test_memory_pool           test_memory_pool.cpp)
osal_add_test(test_ring_buffer           test_ring_buffer.cpp)
osal_add_test(test_thread_local_data     test_thread_local_data.cpp)
osal_add_test(test_spinlock              test_spinlock.cpp)
osal_add_test(test_irq_mask_guard        test_irq_mask_guard.cpp)
osal_add_test(test_barrier               test_barrier.cpp)
osal_add_test(test_embedded_adapters     test_embedded_adapters.cpp)
osal_add_test(test_cancellation_wait    test_cancellation_wait.cpp)
osal_add_test(test_checked_lifecycle    test_checked_lifecycle.cpp)
osal_add_test(test_failure_policy       test_failure_policy.cpp)
osal_add_test(test_diagnostics          test_diagnostics.cpp)
osal_add_test(test_native_semantics     test_native_semantics.cpp)

if(OSAL_BACKEND STREQUAL "BAREMETAL")
    osal_add_test(test_irq_mask_guard_bsp test_irq_mask_guard.cpp)
    target_compile_definitions(test_irq_mask_guard_bsp PRIVATE
        OSAL_TEST_BAREMETAL_IRQ_HOOKS OSAL_CFG_INLINE_IRQ_GUARD=0)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    # GNU --wrap only sees unresolved references. Keep OSAL fault injection
    # callers separate from the backend even if the library uses LTO.
    set_target_properties(test_failure_policy test_checked_lifecycle test_cancellation_wait test_queue
        PROPERTIES INTERPROCEDURAL_OPTIMIZATION OFF)
    target_compile_definitions(test_failure_policy PRIVATE OSAL_TEST_CONDVAR_WAIT_FAULTS)
    target_link_options(test_failure_policy PRIVATE "LINKER:--wrap=osal_condvar_wait")
    target_compile_definitions(test_checked_lifecycle PRIVATE OSAL_TEST_CHECKED_LIFECYCLE_FAULT_INJECTION)
    target_link_options(test_checked_lifecycle PRIVATE
        "LINKER:--wrap=osal_semaphore_destroy"
        "LINKER:--wrap=osal_timer_destroy"
        "LINKER:--wrap=osal_queue_destroy"
        "LINKER:--wrap=osal_work_queue_destroy"
        "LINKER:--wrap=osal_queue_create")
    target_compile_definitions(test_cancellation_wait PRIVATE
        OSAL_TEST_WAIT_SIGNAL_FAULTS OSAL_TEST_WAIT_SIGNAL_DESTROY_FAULTS OSAL_TEST_STOP_SOURCE_FAULTS)
    target_link_options(test_cancellation_wait PRIVATE
        "LINKER:--wrap=osal_semaphore_create"
        "LINKER:--wrap=osal_semaphore_take"
        "LINKER:--wrap=osal_semaphore_give"
        "LINKER:--wrap=osal_semaphore_destroy"
        "LINKER:--wrap=osal_mutex_create_config"
        "LINKER:--wrap=osal_condvar_create"
        "LINKER:--wrap=osal_mutex_lock"
        "LINKER:--wrap=osal_condvar_notify_all")
    target_compile_definitions(test_queue PRIVATE OSAL_TEST_QUEUE_FAULT_INJECTION)
    if(OSAL_BACKEND MATCHES "^(LINUX|POSIX)$")
        osal_add_test(test_native_faults test_native_faults.cpp)
        target_link_options(test_native_faults PRIVATE
            "LINKER:--wrap=pthread_rwlock_rdlock" "LINKER:--wrap=pthread_rwlock_wrlock"
            "LINKER:--wrap=pthread_rwlock_unlock" "LINKER:--wrap=pthread_rwlock_destroy"
            "LINKER:--wrap=pthread_cond_destroy" "LINKER:--wrap=pthread_barrier_destroy"
            "LINKER:--wrap=sem_destroy" "LINKER:--wrap=sem_init"
            "LINKER:--wrap=sem_trywait" "LINKER:--wrap=pthread_mutex_unlock"
            "LINKER:--wrap=pthread_mutex_lock" "LINKER:--wrap=pthread_mutex_trylock" "LINKER:--wrap=sem_wait"
            "LINKER:--wrap=sem_post" "LINKER:--wrap=pthread_cond_timedwait")
        set_tests_properties(test_native_faults PROPERTIES TIMEOUT 10)
        if(OSAL_BACKEND STREQUAL "POSIX")
            target_compile_definitions(test_native_faults PRIVATE TEST_POSIX_TIMER)
        endif()
        target_compile_definitions(test_work_queue PRIVATE OSAL_TEST_FLUSH_WAIT)
        target_link_options(test_work_queue PRIVATE "LINKER:--wrap=pthread_cond_timedwait" "LINKER:--wrap=pthread_join" "LINKER:--wrap=pthread_cond_init" "LINKER:--wrap=pthread_cond_destroy")
        set_tests_properties(test_work_queue PROPERTIES TIMEOUT 30)
        target_compile_definitions(test_queue PRIVATE OSAL_TEST_PTHREAD_TIMING)
        target_link_options(test_queue PRIVATE "LINKER:--wrap=pthread_cond_timedwait" "LINKER:--wrap=nanosleep")
        set_tests_properties(test_queue PROPERTIES TIMEOUT 30)
    endif()
    target_link_options(test_queue PRIVATE
        "LINKER:--wrap=osal_queue_create"
        "LINKER:--wrap=osal_queue_receive"
    )
    if(OSAL_BACKEND STREQUAL "LINUX")
        target_compile_definitions(test_timer PRIVATE OSAL_TEST_TIMER_FAULT_INJECTION)
        target_link_options(test_timer PRIVATE "LINKER:--wrap=poll")
        osal_add_test(test_delayable_work_faults test_delayable_work_faults.cpp)
        set_target_properties(test_delayable_work_faults PROPERTIES INTERPROCEDURAL_OPTIMIZATION OFF)
        if(CMAKE_INTERPROCEDURAL_OPTIMIZATION)
            # This test wraps the C bridge's backend calls as well as the C++ wrappers.
            target_sources(test_delayable_work_faults PRIVATE "${PROJECT_SOURCE_DIR}/src/common/osal_c.cpp")
        endif()
        target_compile_definitions(test_delayable_work_faults PRIVATE OSAL_TEST_DYNAMIC_TICK_PERIOD)
        target_link_options(test_delayable_work_faults PRIVATE
            "LINKER:--wrap=osal_clock_monotonic_ms"
            "LINKER:--wrap=osal_clock_ticks"
            "LINKER:--wrap=osal_clock_tick_period_us"
            "LINKER:--wrap=osal_queue_create"
            "LINKER:--wrap=osal_queue_receive"
            "LINKER:--wrap=osal_timer_create"
            "LINKER:--wrap=osal_timer_destroy"
            "LINKER:--wrap=osal_timer_start"
            "LINKER:--wrap=osal_timer_stop"
            "LINKER:--wrap=osal_timer_set_period"
            "LINKER:--wrap=osal_work_queue_submit")
    endif()
endif()

# ---------------------------------------------------------------------------
# C API test — links a pure-C compilation check with a doctest C++ harness
# ---------------------------------------------------------------------------
add_executable(test_c_api test_c_api.cpp c_api_c_check.c)
target_link_libraries(test_c_api PRIVATE microsal doctest::doctest)
target_compile_definitions(test_c_api PRIVATE
    DOCTEST_CONFIG_NO_EXCEPTIONS_BUT_WITH_ALL_ASSERTS
)
osal_target_enable_alignment_diagnostics(test_c_api)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    # C++ flags
    set_source_files_properties(test_c_api.cpp PROPERTIES COMPILE_OPTIONS "-fno-exceptions")
    # C flags — compile as C11 to prove header C-compatibility
    set_source_files_properties(c_api_c_check.c PROPERTIES
        LANGUAGE C
        COMPILE_OPTIONS "-std=c11;-Wall;-Wextra;-Wpedantic"
    )
endif()
add_test(NAME test_c_api COMMAND test_c_api)

# ---------------------------------------------------------------------------
# Channel / pub-sub tests
# ---------------------------------------------------------------------------
add_subdirectory(bus)

if(MICROSAL_BUILD_STRESS_TESTS)
    if(NOT OSAL_BACKEND STREQUAL "LINUX")
        message(FATAL_ERROR "MICROSAL_BUILD_STRESS_TESTS is currently supported only with OSAL_BACKEND=LINUX.")
    endif()
    add_subdirectory(stress)
endif()

if(OSAL_BACKEND STREQUAL "LINUX" OR OSAL_BACKEND STREQUAL "POSIX")
    add_test(NAME test_version_consistency
        COMMAND ${CMAKE_COMMAND} "-DOSAL_TEST_BINARY_DIR=${CMAKE_CURRENT_BINARY_DIR}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/test_version_consistency.cmake")
    if(OSAL_BACKEND STREQUAL "LINUX")
        add_test(NAME test_abi_guard_mismatches
            COMMAND ${CMAKE_COMMAND}
                "-DCXX=${CMAKE_CXX_COMPILER}"
                "-DCXX_FLAGS=${CMAKE_CXX_FLAGS}"
                "-DLINKER_FLAGS=${CMAKE_EXE_LINKER_FLAGS}"
                "-DINCLUDE_DIR=${PROJECT_SOURCE_DIR}/include"
                "-DUTIL_INCLUDE=$<TARGET_PROPERTY:micro::core,INTERFACE_INCLUDE_DIRECTORIES>"
                "-DLIBRARY=$<TARGET_FILE:microsal>"
                "-DTICK_WIDTH=${OSAL_TICK_WIDTH}"
                "-DNATIVE_TICK_BITS=${_OSAL_NATIVE_TICK_BITS}"
                "-DDIAGNOSTICS=${OSAL_DIAGNOSTICS}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/check_abi_guard.cmake")
    endif()
    if(OSAL_BACKEND STREQUAL "LINUX" AND CMAKE_SIZEOF_VOID_P EQUAL 8 AND
       CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$")
        add_executable(test_c_abi_snapshot abi/c_abi_snapshot.c)
        target_include_directories(test_c_abi_snapshot PRIVATE "${PROJECT_SOURCE_DIR}/include")
        target_compile_definitions(test_c_abi_snapshot PRIVATE OSAL_CFG_TICK_TYPE_U32)
        set_target_properties(test_c_abi_snapshot PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)
        add_test(NAME test_c_abi_baseline
            COMMAND ${CMAKE_COMMAND}
                "-DEXECUTABLE=$<TARGET_FILE:test_c_abi_snapshot>"
                "-DBASELINE=${CMAKE_CURRENT_SOURCE_DIR}/abi/c_abi_x86_64_linux.txt"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/abi/compare_abi_snapshot.cmake")

        if(OSAL_TICK_WIDTH STREQUAL "32" AND OSAL_NATIVE_TICK_BITS STREQUAL "AUTO" AND
           OSAL_DIAGNOSTICS STREQUAL "OFF" AND (NOT CMAKE_CXX_STANDARD OR CMAKE_CXX_STANDARD STREQUAL "20"))
            add_executable(test_cxx_abi_snapshot abi/cxx_abi_snapshot.cpp)
            target_link_libraries(test_cxx_abi_snapshot PRIVATE microsal)
            add_test(NAME test_cxx_abi_baseline
                COMMAND ${CMAKE_COMMAND}
                    "-DEXECUTABLE=$<TARGET_FILE:test_cxx_abi_snapshot>"
                    "-DBASELINE=${CMAKE_CURRENT_SOURCE_DIR}/abi/cxx_abi_x86_64_linux.txt"
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/abi/compare_abi_snapshot.cmake")
        endif()
    endif()
    osal_add_test(test_mutex_policy test_mutex_policy.cpp)
    osal_add_test(test_backend_conformance test_backend_conformance.cpp)
    osal_add_test(test_emulation_concurrency test_emulation_concurrency.cpp)

    file(READ "${PROJECT_SOURCE_DIR}/README.md" readme)
    string(REGEX MATCH "```cpp\n([^`]+)```" example "${readme}")
    if(NOT example)
        message(FATAL_ERROR "README C++ quick-start example was not found")
    endif()
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/readme_example.cpp" "${CMAKE_MATCH_1}")
    add_executable(test_readme_example "${CMAKE_CURRENT_BINARY_DIR}/readme_example.cpp")
    target_link_libraries(test_readme_example PRIVATE microsal)
    add_test(NAME test_readme_example COMMAND test_readme_example)

    if(NOT microUtil_DIR)
        get_target_property(util_source micro::core SOURCE_DIR)
    endif()
    configure_file(test_package.cmake.in test_package.cmake @ONLY)
    add_test(NAME test_installed_package
        COMMAND ${CMAKE_COMMAND} "-DOSAL_TEST_CONFIG=$<CONFIG>"
            -P "${CMAKE_CURRENT_BINARY_DIR}/test_package.cmake")
endif()
