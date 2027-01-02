// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file capabilities.hpp
/// @brief Compile-time capability detection for OSAL backends
/// @details Each backend specialises microsal::capabilities<Backend> to advertise
///          what primitives and operations it exposes through MicrOSAL. Flags
///          without the @c native_ prefix may be satisfied by shared emulations.
///          Client code can conditionally enable features with @c if constexpr, while the
///          C++20 concept @c microsal::backend_capabilities_spec validates that each
///          backend exposes the full flag set with short diagnostics.
///
///          Example:
///          @code
///          if constexpr (microsal::capabilities<microsal::active_backend>::has_recursive_mutex) {
///              // use native recursive mutex
///          } else {
///              // fall back to emulated version
///          }
///          @endcode
/// @ingroup osal_core
#pragma once

#ifndef MICROSAL_CAPABILITIES_HPP
#define MICROSAL_CAPABILITIES_HPP

#include "detail/atomic_compat.hpp"
#include <cstddef>
#include <cstdint>
#include <limits>

#if defined(OSAL_BACKEND_FREERTOS) && __has_include(<FreeRTOSConfig.h>)
// Read the application settings without requiring kernel headers in SDK-free probes.
#include <FreeRTOSConfig.h>
#endif

namespace microsal
{

/// @defgroup osal_capabilities OSAL Capabilities
/// @brief Compile-time feature flags per backend.
/// @{

// ---------------------------------------------------------------------------
// Backend tag types (forward declarations)
// ---------------------------------------------------------------------------

/// @brief Tag for the FreeRTOS backend.
struct backend_freertos
{
};
/// @brief Tag for the Zephyr RTOS backend.
struct backend_zephyr
{
};
/// @brief Tag for the ThreadX/Azure RTOS backend.
struct backend_threadx
{
};
/// @brief Tag for the PX5 RTOS backend.
struct backend_px5
{
};
/// @brief Tag for the POSIX (pthreads) backend.
struct backend_posix
{
};
/// @brief Tag for the Linux native API backend.
struct backend_linux
{
};
/// @brief Tag for the bare-metal (no OS) backend.
struct backend_baremetal
{
};
/// @brief Tag for the VxWorks backend.
struct backend_vxworks
{
};
/// @brief Tag for the NuttX RTOS backend.
struct backend_nuttx
{
};
/// @brief Tag for the Micrium µC/OS-III backend.
struct backend_micrium
{
};
/// @brief Tag for the ChibiOS/RT backend.
struct backend_chibios
{
};
/// @brief Tag for the SEGGER embOS backend.
struct backend_embos
{
};
/// @brief Tag for the QNX Neutrino backend.
struct backend_qnx
{
};
/// @brief Tag for the RTEMS backend.
struct backend_rtems
{
};
/// @brief Tag for the INTEGRITY RTOS backend.
struct backend_integrity
{
};
/// @brief Tag for the CMSIS-RTOS v1 backend.
struct backend_cmsis_rtos
{
};
/// @brief Tag for the CMSIS-RTOS2 (v2) backend.
struct backend_cmsis_rtos2
{
};

namespace detail
{

struct default_capability_extensions
{
    /// @brief Timer storage can be reclaimed after start has been attempted.
    static constexpr bool can_reclaim_after_start = true;
    /// @brief Largest queue item supported at compile time, in bytes.
    static constexpr std::size_t queue_max_item_bytes = std::numeric_limits<std::size_t>::max();
    /// @brief Backend accepts an explicit no-priority-inheritance mutex policy.
    static constexpr bool supports_explicit_mutex_protocol_none = false;
    /// @brief Backend supports priority-ceiling mutexes.
    static constexpr bool has_priority_ceiling = false;
    /// @brief Backend supports robust mutex ownership recovery.
    static constexpr bool has_robust_mutex = false;
    /// @brief Backend tick period is fixed at one millisecond.
    static constexpr bool has_fixed_millisecond_tick_period = false;
    /// @brief Compile-time tick rate in Hz, or 0 when clock_utils must query the period at runtime.
    static constexpr std::uint32_t fixed_tick_hz = 0U;
};

template<typename Backend>
struct capability_extensions : default_capability_extensions
{
};

template<>
struct capability_extensions<backend_zephyr> : default_capability_extensions
{
#if defined(CONFIG_SMP) && CONFIG_SMP
    static constexpr bool can_reclaim_after_start = false;
#else
    static constexpr bool can_reclaim_after_start = true;
#endif
    static constexpr std::size_t queue_max_item_bytes = std::numeric_limits<std::size_t>::max();
#if defined(CONFIG_SYS_CLOCK_TICKS_PER_SEC)
    // Exact rate: 1'000'000 / Hz truncates, e.g. 30 us instead of 30.52 us at 32768 Hz.
    static constexpr std::uint32_t fixed_tick_hz = CONFIG_SYS_CLOCK_TICKS_PER_SEC;
#endif
};

template<>
struct capability_extensions<backend_threadx> : default_capability_extensions
{
    static constexpr bool        can_reclaim_after_start = true;
    static constexpr std::size_t queue_max_item_bytes    = 16U * sizeof(std::uint32_t);
};

template<>
struct capability_extensions<backend_px5> : capability_extensions<backend_threadx>
{
    static constexpr bool can_reclaim_after_start = false;
};

template<>
struct capability_extensions<backend_vxworks> : default_capability_extensions
{
    static constexpr bool        can_reclaim_after_start = false;
    static constexpr std::size_t queue_max_item_bytes    = std::numeric_limits<std::size_t>::max();
};

template<>
struct capability_extensions<backend_nuttx> : capability_extensions<backend_vxworks>
{
    static constexpr bool can_reclaim_after_start = true;
};

template<>
struct capability_extensions<backend_micrium> : capability_extensions<backend_vxworks>
{
};

template<>
struct capability_extensions<backend_chibios> : capability_extensions<backend_vxworks>
{
};

template<>
struct capability_extensions<backend_embos> : capability_extensions<backend_vxworks>
{
};

template<>
struct capability_extensions<backend_cmsis_rtos> : default_capability_extensions
{
    static constexpr bool        can_reclaim_after_start = false;
    static constexpr std::size_t queue_max_item_bytes    = sizeof(std::uint32_t);
};

template<>
struct capability_extensions<backend_cmsis_rtos2> : capability_extensions<backend_vxworks>
{
};

template<>
struct capability_extensions<backend_posix> : default_capability_extensions
{
    static constexpr bool supports_explicit_mutex_protocol_none = true;
    static constexpr bool has_priority_ceiling                  = true;
#if defined(__linux__)
    static constexpr bool has_robust_mutex = true;
#else
    static constexpr bool has_robust_mutex = false;
#endif
    static constexpr bool has_fixed_millisecond_tick_period = true;
};

template<>
struct capability_extensions<backend_linux> : capability_extensions<backend_posix>
{
};

template<>
struct capability_extensions<backend_baremetal> : default_capability_extensions
{
    static constexpr bool has_fixed_millisecond_tick_period = true;
};

}  // namespace detail

// ---------------------------------------------------------------------------
// Native thread-local data capability trait
// ---------------------------------------------------------------------------

/// @brief Backend-native TLS capability (separate from emulated TLS support).
template<typename Backend>
struct native_thread_local_data_capability
{
    static constexpr bool value = false;
};

template<>
struct native_thread_local_data_capability<backend_posix>
{
    static constexpr bool value = true;
};

template<>
struct native_thread_local_data_capability<backend_linux>
{
    static constexpr bool value = true;
};

template<>
struct native_thread_local_data_capability<backend_nuttx>
{
    static constexpr bool value = true;
};

template<>
struct native_thread_local_data_capability<backend_qnx>
{
    static constexpr bool value = true;
};

template<>
struct native_thread_local_data_capability<backend_rtems>
{
    static constexpr bool value = true;
};

template<>
struct native_thread_local_data_capability<backend_integrity>
{
    static constexpr bool value = true;
};

template<>
struct native_thread_local_data_capability<backend_freertos>
{
#if defined(configNUM_THREAD_LOCAL_STORAGE_POINTERS) && (configNUM_THREAD_LOCAL_STORAGE_POINTERS > 0)
    static constexpr bool value = true;
#else
    static constexpr bool value = false;
#endif
};

/// @brief True when a backend has a native TLS primitive available.
template<typename Backend>
inline constexpr bool has_native_thread_local_data = native_thread_local_data_capability<Backend>::value;

// ---------------------------------------------------------------------------
// Optional draft APIs — disabled until backends opt in
// ---------------------------------------------------------------------------

/// @brief Backend reports per-thread stack low-watermark information.
template<typename Backend>
struct thread_stack_watermark_capability
{
    static constexpr bool value = false;
};

/// @brief Backend reports accumulated execution time per thread.
template<typename Backend>
struct thread_execution_time_capability
{
    static constexpr bool value = false;
};

/// @brief Backend reports per-thread CPU load / runtime-share information.
template<typename Backend>
struct thread_cpu_load_stats_capability
{
    static constexpr bool value = false;
};

/// @brief Backend can provide a comparable opaque thread identity token.
template<typename Backend>
struct thread_identity_query_capability
{
    static constexpr bool value = false;
};

/// @brief Backend can query a thread's current priority.
template<typename Backend>
struct thread_priority_query_capability
{
    static constexpr bool value = false;
};

/// @brief Backend can query a thread's current affinity mask.
template<typename Backend>
struct thread_affinity_query_capability
{
    static constexpr bool value = false;
};

/// @brief Backend exposes a dedicated high-resolution clock API path.
template<typename Backend>
struct high_resolution_clock_capability
{
    static constexpr bool value = false;
};

/// @brief Backend can report the current CPU/core for the running thread.
template<typename Backend>
struct current_cpu_query_capability
{
    static constexpr bool value = false;
};

/// @brief Backend provides an interrupt-mask guard suitable for very short sections.
template<typename Backend>
struct irq_mask_guard_capability
{
    static constexpr bool value = false;
};

template<>
struct irq_mask_guard_capability<backend_baremetal>
{
#if defined(OSAL_BM_IRQ_LOCK) && defined(OSAL_BM_IRQ_UNLOCK)
    static constexpr bool value = true;
#elif defined(OSAL_BM_TEST_SELF_TICK)
    static constexpr bool value = true;
#elif defined(__ARM_ARCH_PROFILE) && (__ARM_ARCH_PROFILE == 'M')
    static constexpr bool value = true;
#else
    static constexpr bool value = false;
#endif
};

template<>
struct irq_mask_guard_capability<backend_zephyr>
{
    static constexpr bool value = true;
};

template<>
struct irq_mask_guard_capability<backend_freertos>
{
    static constexpr bool value = true;
};

template<>
struct thread_stack_watermark_capability<backend_zephyr>
{
#if defined(CONFIG_THREAD_STACK_INFO) && (CONFIG_THREAD_STACK_INFO == 1) && defined(CONFIG_INIT_STACKS) && \
    (CONFIG_INIT_STACKS == 1)
    static constexpr bool value = true;
#else
    static constexpr bool value = false;
#endif
};

template<>
struct thread_identity_query_capability<backend_zephyr>
{
    static constexpr bool value = true;
};

template<>
struct thread_priority_query_capability<backend_zephyr>
{
    static constexpr bool value = true;
};

template<>
struct thread_affinity_query_capability<backend_zephyr>
{
#if defined(CONFIG_SCHED_CPU_MASK)
    static constexpr bool value = true;
#else
    static constexpr bool value = false;
#endif
};

template<>
struct current_cpu_query_capability<backend_zephyr>
{
#if defined(CONFIG_MP_MAX_NUM_CPUS) && (CONFIG_MP_MAX_NUM_CPUS > 1)
    static constexpr bool value = false;
#else
    static constexpr bool value = true;
#endif
};

template<>
struct thread_execution_time_capability<backend_posix>
{
    static constexpr bool value = true;
};

template<>
struct thread_identity_query_capability<backend_posix>
{
    static constexpr bool value = true;
};

template<>
struct thread_priority_query_capability<backend_posix>
{
    static constexpr bool value = true;
};

template<>
struct thread_execution_time_capability<backend_linux>
{
    static constexpr bool value = true;
};

template<>
struct thread_identity_query_capability<backend_linux>
{
    static constexpr bool value = true;
};

template<>
struct thread_priority_query_capability<backend_linux>
{
    static constexpr bool value = true;
};

template<>
struct thread_affinity_query_capability<backend_linux>
{
    static constexpr bool value = true;
};

template<>
struct current_cpu_query_capability<backend_linux>
{
    static constexpr bool value = true;
};

template<>
struct thread_stack_watermark_capability<backend_freertos>
{
#if (defined(INCLUDE_uxTaskGetStackHighWaterMark2) && (INCLUDE_uxTaskGetStackHighWaterMark2 == 1)) || \
    (defined(INCLUDE_uxTaskGetStackHighWaterMark) && (INCLUDE_uxTaskGetStackHighWaterMark == 1))
    static constexpr bool value = true;
#else
    static constexpr bool value = false;
#endif
};

template<>
struct thread_identity_query_capability<backend_freertos>
{
#if defined(INCLUDE_xTaskGetCurrentTaskHandle) && (INCLUDE_xTaskGetCurrentTaskHandle == 1)
    static constexpr bool value = true;
#else
    static constexpr bool value = false;
#endif
};

template<>
struct thread_priority_query_capability<backend_freertos>
{
#if defined(INCLUDE_uxTaskPriorityGet) && (INCLUDE_uxTaskPriorityGet == 1)
    static constexpr bool value = true;
#else
    static constexpr bool value = false;
#endif
};

template<>
struct high_resolution_clock_capability<backend_zephyr>
{
#if defined(CONFIG_TIMER_HAS_64BIT_CYCLE_COUNTER) && (CONFIG_TIMER_HAS_64BIT_CYCLE_COUNTER == 1)
    static constexpr bool value = true;
#else
    static constexpr bool value = false;
#endif
};

template<>
struct high_resolution_clock_capability<backend_posix>
{
    static constexpr bool value = true;
};

template<>
struct high_resolution_clock_capability<backend_linux>
{
    static constexpr bool value = true;
};

// ---------------------------------------------------------------------------
// capabilities primary template — all features disabled by default
// ---------------------------------------------------------------------------

/// @brief Compile-time capability descriptor for an OSAL backend.
/// @tparam Backend  One of the microsal::backend_* tag types.
/// @details Capability flags and limits are @c static constexpr values.
///          Un-specialised backends have all features disabled; specialisations
///          opt in below.
template<typename Backend>
struct capabilities : detail::capability_extensions<Backend>
{
    // ----- mutex -----------------------------------------------------------
    /// @brief Backend provides native recursive mutex (no emulation needed).
    static constexpr bool has_recursive_mutex = false;
    /// @brief Mutex lock supports a timeout argument.
    static constexpr bool has_timed_mutex = false;
    /// @brief Mutex implementation provides priority-inheritance to prevent priority inversion.
    static constexpr bool has_priority_inheritance = false;

    // ----- semaphore -------------------------------------------------------
    /// @brief Semaphore give/take can be called from ISR context.
    static constexpr bool has_isr_semaphore = false;
    /// @brief Semaphore supports timed take (take_for / take_until).
    static constexpr bool has_timed_semaphore = false;

    // ----- thread ----------------------------------------------------------
    /// @brief Thread creation supports CPU affinity setting.
    static constexpr bool has_thread_affinity = false;
    /// @brief Thread join supports a timeout (join_for / join_until).
    static constexpr bool has_timed_join = false;
    /// @brief Backend provides native thread suspend/resume operations.
    static constexpr bool has_thread_suspend_resume = false;
    /// @brief Backend supports thread-local key/value storage.
    static constexpr bool has_thread_local_data = true;
    /// @brief Thread priority can be changed at runtime.
    static constexpr bool has_dynamic_thread_priority = false;
    /// @brief Backend provides direct-to-task lightweight notifications (no queue or semaphore).
    static constexpr bool has_task_notification = false;
    /// @brief Backend provides runtime stack-overflow detection (canary or watermark).
    static constexpr bool has_stack_overflow_detection = false;
    /// @brief Backend exposes per-task CPU-load / run-time statistics.
    static constexpr bool has_cpu_load_stats = false;

    // ----- queue -----------------------------------------------------------
    /// @brief Queue send/receive can be called from ISR context.
    static constexpr bool has_isr_queue = false;
    /// @brief Queue supports timed send/receive.
    static constexpr bool has_timed_queue = false;

    // ----- timer -----------------------------------------------------------
    /// @brief Backend provides native software timers.
    static constexpr bool has_timer = false;
    /// @brief Timer callback can be configured as periodic (auto-reload).
    static constexpr bool has_periodic_timer = false;
    /// @brief Timer expiry callbacks may run in ISR/interrupt context.
    static constexpr bool timer_callbacks_may_run_in_isr = false;

    // ----- event flags -----------------------------------------------------
    /// @brief Backend provides native event flag groups.
    static constexpr bool has_native_event_flags = false;
    /// @brief Event flags support ISR-safe set/clear.
    static constexpr bool has_isr_event_flags = false;
    /// @brief Event flags support timed wait.
    static constexpr bool has_timed_event_flags = false;

    // ----- wait-set --------------------------------------------------------
    /// @brief Backend provides a native wait-set / poll mechanism.
    static constexpr bool has_wait_set = false;

    // ----- condition variable -----------------------------------------------
    /// @brief Backend provides a native condition variable.
    static constexpr bool has_native_condvar = false;

    // ----- work queue ------------------------------------------------------
    /// @brief Backend provides a native work queue primitive.
    static constexpr bool has_native_work_queue = false;
    /// @brief Work queue submit supports ISR-safe submission.
    static constexpr bool has_isr_work_queue_submit = false;

    // ----- memory pool -----------------------------------------------------
    /// @brief Backend provides a native fixed-size block pool allocator.
    static constexpr bool has_native_memory_pool = false;

    // ----- stream / message buffer -----------------------------------------
    /// @brief Backend provides native stream buffers (e.g. FreeRTOS xStreamBuffer).
    static constexpr bool has_native_stream_buffer = false;
    /// @brief Stream/message buffer send can be called from ISR context.
    static constexpr bool has_isr_stream_buffer = false;
    /// @brief Backend provides native message buffers (length-prefixed, distinct from stream buffers).
    static constexpr bool has_native_message_buffer = false;
    /// @brief Message buffer send can be called from ISR context.
    static constexpr bool has_isr_message_buffer = false;

    // ----- read-write lock -------------------------------------------------
    /// @brief Backend provides a native read-write lock.
    static constexpr bool has_native_rwlock = false;

    // ----- spinlock --------------------------------------------------------
    /// @brief Backend provides a native spinlock primitive.
    static constexpr bool has_spinlock = false;

    // ----- barrier ---------------------------------------------------------
    /// @brief Backend provides a thread barrier / rendezvous point.
    static constexpr bool has_barrier = false;

    // ----- clock -----------------------------------------------------------
    /// @brief Backend provides a monotonic clock with at least ms resolution.
    static constexpr bool has_monotonic_clock = false;
    /// @brief Backend provides a system (wall-clock) source.
    static constexpr bool has_system_clock = false;
    /// @brief Clock tick resolution is <= 1 ms.
    static constexpr bool has_high_resolution = false;
};

// ---------------------------------------------------------------------------
// capabilities specialisations — one per backend
// ---------------------------------------------------------------------------

/// @brief FreeRTOS capability flags.
template<>
struct capabilities<backend_freertos> : detail::capability_extensions<backend_freertos>
{
    static constexpr bool has_recursive_mutex      = true;
    static constexpr bool has_timed_mutex          = true;
    static constexpr bool has_priority_inheritance = true;  // xSemaphoreCreateMutex uses PI
    static constexpr bool has_isr_semaphore        = true;
    static constexpr bool has_timed_semaphore      = true;
    static constexpr bool has_thread_affinity      = false;  // SMP FreeRTOS only
    static constexpr bool has_timed_join           = false;
#if defined(INCLUDE_vTaskSuspend) && (INCLUDE_vTaskSuspend == 1)
    static constexpr bool has_thread_suspend_resume = true;
#else
    static constexpr bool has_thread_suspend_resume = false;
#endif
    static constexpr bool has_thread_local_data = true;
#if defined(INCLUDE_vTaskPrioritySet) && (INCLUDE_vTaskPrioritySet == 1)
    static constexpr bool has_dynamic_thread_priority = true;
#else
    static constexpr bool has_dynamic_thread_priority = false;
#endif
    static constexpr bool has_task_notification = true;  // xTaskNotify / xTaskNotifyFromISR
#if defined(configCHECK_FOR_STACK_OVERFLOW) && (configCHECK_FOR_STACK_OVERFLOW > 0)
    static constexpr bool has_stack_overflow_detection = true;
#else
    static constexpr bool has_stack_overflow_detection = false;
#endif
#if defined(configGENERATE_RUN_TIME_STATS) && (configGENERATE_RUN_TIME_STATS == 1)
    static constexpr bool has_cpu_load_stats = true;
#else
    static constexpr bool has_cpu_load_stats = false;
#endif
    static constexpr bool has_isr_queue                  = true;
    static constexpr bool has_timed_queue                = true;
    static constexpr bool has_timer                      = true;
    static constexpr bool has_periodic_timer             = true;
    static constexpr bool timer_callbacks_may_run_in_isr = false;
    static constexpr bool has_native_event_flags         = true;
    static constexpr bool has_isr_event_flags            = true;
    static constexpr bool has_timed_event_flags          = true;
    static constexpr bool has_wait_set                   = false;
    static constexpr bool has_native_condvar             = false;
    static constexpr bool has_native_work_queue          = false;
    static constexpr bool has_isr_work_queue_submit      = false;
    static constexpr bool has_native_memory_pool         = false;
    static constexpr bool has_native_stream_buffer       = false;
    static constexpr bool has_isr_stream_buffer          = std::atomic<std::size_t>::is_always_lock_free;
    static constexpr bool has_native_message_buffer      = true;  // xMessageBufferCreate
    static constexpr bool has_isr_message_buffer         = true;  // xMessageBufferSendFromISR
    static constexpr bool has_native_rwlock              = false;
    static constexpr bool has_spinlock                   = false;
    static constexpr bool has_barrier                    = true;  // shared emulated barrier
    static constexpr bool has_monotonic_clock            = true;
    static constexpr bool has_system_clock               = false;
    static constexpr bool has_high_resolution            = false;
};

/// @brief Zephyr RTOS capability flags.
template<>
struct capabilities<backend_zephyr> : detail::capability_extensions<backend_zephyr>
{
    static constexpr bool has_recursive_mutex      = true;  // k_mutex is recursive by default
    static constexpr bool has_timed_mutex          = true;
    static constexpr bool has_priority_inheritance = true;  // k_mutex uses PI by design
    static constexpr bool has_isr_semaphore        = true;
    static constexpr bool has_timed_semaphore      = true;
#if defined(CONFIG_SCHED_CPU_MASK)
    static constexpr bool has_thread_affinity = true;
#else
    static constexpr bool has_thread_affinity = false;
#endif
    static constexpr bool has_timed_join              = true;
    static constexpr bool has_thread_suspend_resume   = true;
    static constexpr bool has_thread_local_data       = true;
    static constexpr bool has_dynamic_thread_priority = true;  // k_thread_priority_set
    static constexpr bool has_task_notification       = false;
#if defined(CONFIG_STACK_SENTINEL) || defined(CONFIG_HW_STACK_PROTECTION) || defined(CONFIG_STACK_CANARIES)
    static constexpr bool has_stack_overflow_detection = true;
#else
    static constexpr bool has_stack_overflow_detection = false;
#endif
#if defined(CONFIG_THREAD_RUNTIME_STATS) && CONFIG_THREAD_RUNTIME_STATS
    static constexpr bool has_cpu_load_stats = true;
#else
    static constexpr bool has_cpu_load_stats = false;
#endif
    static constexpr bool has_isr_queue                  = true;
    static constexpr bool has_timed_queue                = true;
    static constexpr bool has_timer                      = true;
    static constexpr bool has_periodic_timer             = true;
    static constexpr bool timer_callbacks_may_run_in_isr = true;
    static constexpr bool has_native_event_flags         = true;  // k_event
    static constexpr bool has_isr_event_flags            = true;  // k_event_post ISR-safe
    static constexpr bool has_timed_event_flags          = true;
    static constexpr bool has_wait_set                   = false;
    static constexpr bool has_native_condvar             = true;  // k_condvar
    static constexpr bool has_native_work_queue          = true;  // k_work_queue
    static constexpr bool has_isr_work_queue_submit      = true;
    static constexpr bool has_native_memory_pool         = false;  // emulated via bitmap + sync primitives
    static constexpr bool has_native_stream_buffer       = false;
    static constexpr bool has_isr_stream_buffer          = std::atomic<std::size_t>::is_always_lock_free;
    static constexpr bool has_native_message_buffer      = false;
    static constexpr bool has_isr_message_buffer         = false;
    static constexpr bool has_native_rwlock              = false;
    static constexpr bool has_spinlock                   = true;  // k_spinlock
    static constexpr bool has_barrier                    = true;  // shared emulated barrier
    static constexpr bool has_monotonic_clock            = true;
    static constexpr bool has_system_clock               = false;  // system query falls back to uptime
#if defined(CONFIG_TIMER_HAS_64BIT_CYCLE_COUNTER) && CONFIG_TIMER_HAS_64BIT_CYCLE_COUNTER
    static constexpr bool has_high_resolution = true;
#else
    static constexpr bool has_high_resolution = false;
#endif
};

/// @brief ThreadX / Azure RTOS capability flags.
template<>
struct capabilities<backend_threadx> : detail::capability_extensions<backend_threadx>
{
    static constexpr bool has_recursive_mutex            = true;
    static constexpr bool has_timed_mutex                = true;
    static constexpr bool has_priority_inheritance       = true;  // TX_MUTEX_INHERIT
    static constexpr bool has_isr_semaphore              = true;
    static constexpr bool has_timed_semaphore            = true;
    static constexpr bool has_thread_affinity            = false;
    static constexpr bool has_timed_join                 = false;
    static constexpr bool has_thread_suspend_resume      = false;
    static constexpr bool has_thread_local_data          = true;
    static constexpr bool has_dynamic_thread_priority    = true;  // tx_thread_priority_change
    static constexpr bool has_task_notification          = false;
    static constexpr bool has_stack_overflow_detection   = false;
    static constexpr bool has_cpu_load_stats             = false;
    static constexpr bool has_isr_queue                  = true;
    static constexpr bool has_timed_queue                = true;
    static constexpr bool has_timer                      = true;
    static constexpr bool has_periodic_timer             = true;
    static constexpr bool timer_callbacks_may_run_in_isr = false;
    static constexpr bool has_native_event_flags         = true;
    static constexpr bool has_isr_event_flags            = true;
    static constexpr bool has_timed_event_flags          = true;
    static constexpr bool has_wait_set                   = false;
    static constexpr bool has_native_condvar             = false;
    static constexpr bool has_native_work_queue          = false;
    static constexpr bool has_isr_work_queue_submit      = false;
    static constexpr bool has_native_memory_pool         = false;  // shared bitmap allocator
    static constexpr bool has_native_stream_buffer       = false;
    static constexpr bool has_isr_stream_buffer          = false;
    static constexpr bool has_native_message_buffer      = false;
    static constexpr bool has_isr_message_buffer         = false;
    static constexpr bool has_native_rwlock              = false;
    static constexpr bool has_spinlock                   = false;
    static constexpr bool has_barrier                    = true;  // shared emulated barrier
    static constexpr bool has_monotonic_clock            = true;
    static constexpr bool has_system_clock               = false;
    static constexpr bool has_high_resolution            = false;
};

/// @brief PX5 RTOS capability flags.
template<>
struct capabilities<backend_px5> : detail::capability_extensions<backend_px5>
{
    static constexpr bool has_recursive_mutex            = true;
    static constexpr bool has_timed_mutex                = true;
    static constexpr bool has_priority_inheritance       = true;  // PX5 inherits ThreadX mutex PI
    static constexpr bool has_isr_semaphore              = true;
    static constexpr bool has_timed_semaphore            = true;
    static constexpr bool has_thread_affinity            = false;
    static constexpr bool has_timed_join                 = false;
    static constexpr bool has_thread_suspend_resume      = false;
    static constexpr bool has_thread_local_data          = true;
    static constexpr bool has_dynamic_thread_priority    = true;  // px5_thread_priority_change
    static constexpr bool has_task_notification          = false;
    static constexpr bool has_stack_overflow_detection   = false;
    static constexpr bool has_cpu_load_stats             = false;
    static constexpr bool has_isr_queue                  = true;
    static constexpr bool has_timed_queue                = true;
    static constexpr bool has_timer                      = true;
    static constexpr bool has_periodic_timer             = true;
    static constexpr bool timer_callbacks_may_run_in_isr = false;
    static constexpr bool has_native_event_flags         = true;
    static constexpr bool has_isr_event_flags            = true;
    static constexpr bool has_timed_event_flags          = true;
    static constexpr bool has_wait_set                   = true;
    static constexpr bool has_native_condvar             = false;
    static constexpr bool has_native_work_queue          = false;
    static constexpr bool has_isr_work_queue_submit      = false;
    static constexpr bool has_native_memory_pool         = false;  // shared bitmap allocator
    static constexpr bool has_native_stream_buffer       = false;
    static constexpr bool has_isr_stream_buffer          = false;
    static constexpr bool has_native_message_buffer      = false;
    static constexpr bool has_isr_message_buffer         = false;
    static constexpr bool has_native_rwlock              = false;
    static constexpr bool has_spinlock                   = false;
    static constexpr bool has_barrier                    = true;  // shared emulated barrier
    static constexpr bool has_monotonic_clock            = true;
    static constexpr bool has_system_clock               = false;
    static constexpr bool has_high_resolution            = false;
};

/// @brief POSIX (pthreads) capability flags.
template<>
struct capabilities<backend_posix> : detail::capability_extensions<backend_posix>
{
    static constexpr bool has_recursive_mutex            = true;
    static constexpr bool has_timed_mutex                = true;
    static constexpr bool has_priority_inheritance       = true;  // PTHREAD_PRIO_INHERIT
    static constexpr bool has_isr_semaphore              = false;
    static constexpr bool has_timed_semaphore            = true;
    static constexpr bool has_thread_affinity            = false;
    static constexpr bool has_timed_join                 = false;
    static constexpr bool has_thread_suspend_resume      = false;
    static constexpr bool has_thread_local_data          = true;
    static constexpr bool has_dynamic_thread_priority    = true;  // pthread_setschedparam
    static constexpr bool has_task_notification          = false;
    static constexpr bool has_stack_overflow_detection   = false;
    static constexpr bool has_cpu_load_stats             = false;
    static constexpr bool has_isr_queue                  = false;
    static constexpr bool has_timed_queue                = true;
    static constexpr bool has_timer                      = true;
    static constexpr bool has_periodic_timer             = true;
    static constexpr bool timer_callbacks_may_run_in_isr = false;
    static constexpr bool has_native_event_flags         = false;
    static constexpr bool has_isr_event_flags            = false;
    static constexpr bool has_timed_event_flags          = true;
    static constexpr bool has_wait_set                   = true;  // poll()
    static constexpr bool has_native_condvar             = true;  // pthread_cond_t
    static constexpr bool has_native_work_queue          = false;
    static constexpr bool has_isr_work_queue_submit      = false;
    static constexpr bool has_native_memory_pool         = false;
    static constexpr bool has_native_stream_buffer       = false;
    static constexpr bool has_isr_stream_buffer          = false;
    static constexpr bool has_native_message_buffer      = false;
    static constexpr bool has_isr_message_buffer         = false;
    static constexpr bool has_native_rwlock              = true;  // pthread_rwlock_t
    static constexpr bool has_spinlock                   = false;
    static constexpr bool has_barrier                    = true;  // pthread_barrier_t
    static constexpr bool has_monotonic_clock            = true;
    static constexpr bool has_system_clock               = true;
    static constexpr bool has_high_resolution            = true;
};

/// @brief Linux native API capability flags.
template<>
struct capabilities<backend_linux> : detail::capability_extensions<backend_linux>
{
    static constexpr bool has_recursive_mutex            = true;
    static constexpr bool has_timed_mutex                = true;
    static constexpr bool has_priority_inheritance       = true;  // PTHREAD_PRIO_INHERIT
    static constexpr bool has_isr_semaphore              = false;
    static constexpr bool has_timed_semaphore            = true;
    static constexpr bool has_thread_affinity            = true;  // sched_setaffinity
    static constexpr bool has_timed_join                 = false;
    static constexpr bool has_thread_suspend_resume      = false;
    static constexpr bool has_thread_local_data          = true;
    static constexpr bool has_dynamic_thread_priority    = true;  // pthread_setschedparam
    static constexpr bool has_task_notification          = false;
    static constexpr bool has_stack_overflow_detection   = false;
    static constexpr bool has_cpu_load_stats             = false;
    static constexpr bool has_isr_queue                  = false;
    static constexpr bool has_timed_queue                = true;
    static constexpr bool has_timer                      = true;
    static constexpr bool has_periodic_timer             = true;
    static constexpr bool timer_callbacks_may_run_in_isr = false;
    static constexpr bool has_native_event_flags         = false;
    static constexpr bool has_isr_event_flags            = false;
    static constexpr bool has_timed_event_flags          = true;
    static constexpr bool has_wait_set                   = true;  // epoll
    static constexpr bool has_native_condvar             = true;  // pthread_cond_t
    static constexpr bool has_native_work_queue          = false;
    static constexpr bool has_isr_work_queue_submit      = false;
    static constexpr bool has_native_memory_pool         = false;
    static constexpr bool has_native_stream_buffer       = false;
    static constexpr bool has_isr_stream_buffer          = false;
    static constexpr bool has_native_message_buffer      = false;
    static constexpr bool has_isr_message_buffer         = false;
    static constexpr bool has_native_rwlock              = true;  // pthread_rwlock_t
    static constexpr bool has_spinlock                   = false;
    static constexpr bool has_barrier                    = true;  // pthread_barrier_t
    static constexpr bool has_monotonic_clock            = true;
    static constexpr bool has_system_clock               = true;
    static constexpr bool has_high_resolution            = true;
};

/// @brief RTEMS capability flags.
template<>
struct capabilities<backend_rtems> : capabilities<backend_posix>
{
    static constexpr bool supports_explicit_mutex_protocol_none = false;
    static constexpr bool has_priority_ceiling                  = false;
    static constexpr bool has_robust_mutex                      = false;
    static constexpr bool has_fixed_millisecond_tick_period     = false;
};

/// @brief INTEGRITY RTOS capability flags.
template<>
struct capabilities<backend_integrity> : capabilities<backend_posix>
{
    static constexpr bool supports_explicit_mutex_protocol_none = false;
    static constexpr bool has_priority_ceiling                  = false;
    static constexpr bool has_robust_mutex                      = false;
    static constexpr bool has_fixed_millisecond_tick_period     = false;
};

/// @brief Bare-metal capability flags.
template<>
struct capabilities<backend_baremetal> : detail::capability_extensions<backend_baremetal>
{
    static constexpr bool has_recursive_mutex      = false;
    static constexpr bool has_timed_mutex          = true;
    static constexpr bool has_priority_inheritance = false;
    static constexpr bool has_isr_semaphore        = true;
    static constexpr bool has_timed_semaphore      = true;
    static constexpr bool has_thread_affinity      = false;
#if defined(OSAL_BM_TEST_SELF_TICK)
    static constexpr bool has_timed_join = true;
#else
    static constexpr bool has_timed_join = false;
#endif
    static constexpr bool has_thread_suspend_resume    = false;
    static constexpr bool has_thread_local_data        = true;
    static constexpr bool has_dynamic_thread_priority  = false;
    static constexpr bool has_task_notification        = false;
    static constexpr bool has_stack_overflow_detection = false;
    static constexpr bool has_cpu_load_stats           = false;
    static constexpr bool has_isr_queue                = true;
    static constexpr bool has_timed_queue              = true;
    static constexpr bool has_timer                    = true;
    static constexpr bool has_periodic_timer           = true;
#if defined(OSAL_BM_TEST_SELF_TICK)
    static constexpr bool timer_callbacks_may_run_in_isr = false;
#else
    static constexpr bool timer_callbacks_may_run_in_isr = true;
#endif
    static constexpr bool has_native_event_flags    = false;
    static constexpr bool has_isr_event_flags       = true;
    static constexpr bool has_timed_event_flags     = true;
    static constexpr bool has_wait_set              = false;
    static constexpr bool has_native_condvar        = false;
    static constexpr bool has_native_work_queue     = false;
    static constexpr bool has_isr_work_queue_submit = false;
    static constexpr bool has_native_memory_pool    = false;
    static constexpr bool has_native_stream_buffer  = false;
    static constexpr bool has_isr_stream_buffer     = false;
    static constexpr bool has_native_message_buffer = false;
    static constexpr bool has_isr_message_buffer    = false;
    static constexpr bool has_native_rwlock         = false;
    static constexpr bool has_spinlock              = false;
    static constexpr bool has_barrier               = true;  // shared emulated barrier
    static constexpr bool has_monotonic_clock       = true;
    static constexpr bool has_system_clock          = false;
    static constexpr bool has_high_resolution       = false;
};

/// @brief VxWorks capability flags.
template<>
struct capabilities<backend_vxworks> : detail::capability_extensions<backend_vxworks>
{
    static constexpr bool has_recursive_mutex            = true;
    static constexpr bool has_timed_mutex                = true;
    static constexpr bool has_priority_inheritance       = true;  // SEM_INVERSION_SAFE
    static constexpr bool has_isr_semaphore              = true;
    static constexpr bool has_timed_semaphore            = true;
    static constexpr bool has_thread_affinity            = false;
    static constexpr bool has_timed_join                 = false;
    static constexpr bool has_thread_suspend_resume      = false;
    static constexpr bool has_thread_local_data          = true;
    static constexpr bool has_dynamic_thread_priority    = true;  // taskPrioritySet
    static constexpr bool has_task_notification          = false;
    static constexpr bool has_stack_overflow_detection   = false;
    static constexpr bool has_cpu_load_stats             = false;
    static constexpr bool has_isr_queue                  = true;
    static constexpr bool has_timed_queue                = true;
    static constexpr bool has_timer                      = true;
    static constexpr bool has_periodic_timer             = true;
    static constexpr bool timer_callbacks_may_run_in_isr = true;
    static constexpr bool has_native_event_flags         = false;  // per-task events, not per-object
    static constexpr bool has_isr_event_flags            = true;   // emulated via semaphore_give_isr
    static constexpr bool has_timed_event_flags          = true;   // emulated via semaphore timed-take
    static constexpr bool has_wait_set                   = false;
    static constexpr bool has_native_condvar             = true;   // condVarLib
    static constexpr bool has_native_work_queue          = false;  // shared worker-thread emulation
    static constexpr bool has_isr_work_queue_submit      = false;
    static constexpr bool has_native_memory_pool         = false;  // shared bitmap allocator
    static constexpr bool has_native_stream_buffer       = false;
    static constexpr bool has_isr_stream_buffer          = false;
    static constexpr bool has_native_message_buffer      = false;
    static constexpr bool has_isr_message_buffer         = false;
    static constexpr bool has_native_rwlock              = false;
    static constexpr bool has_spinlock                   = false;
    static constexpr bool has_barrier                    = true;  // shared emulated barrier
    static constexpr bool has_monotonic_clock            = true;
    static constexpr bool has_system_clock               = false;
    static constexpr bool has_high_resolution            = false;
};

/// @brief NuttX capability flags.
template<>
struct capabilities<backend_nuttx> : detail::capability_extensions<backend_nuttx>
{
    static constexpr bool has_recursive_mutex            = true;
    static constexpr bool has_timed_mutex                = true;
    static constexpr bool has_priority_inheritance       = true;  // pthread_mutexattr_setprotocol
    static constexpr bool has_isr_semaphore              = false;
    static constexpr bool has_timed_semaphore            = true;
    static constexpr bool has_thread_affinity            = false;
    static constexpr bool has_timed_join                 = false;
    static constexpr bool has_thread_suspend_resume      = false;
    static constexpr bool has_thread_local_data          = true;
    static constexpr bool has_dynamic_thread_priority    = true;  // pthread_setschedparam
    static constexpr bool has_task_notification          = false;
    static constexpr bool has_stack_overflow_detection   = true;  // CONFIG_STACK_CANARIES
    static constexpr bool has_cpu_load_stats             = false;
    static constexpr bool has_isr_queue                  = false;
    static constexpr bool has_timed_queue                = true;
    static constexpr bool has_timer                      = true;
    static constexpr bool has_periodic_timer             = true;
    static constexpr bool timer_callbacks_may_run_in_isr = false;
    static constexpr bool has_native_event_flags         = false;  // condvar-based
    static constexpr bool has_isr_event_flags            = false;
    static constexpr bool has_timed_event_flags          = true;
    static constexpr bool has_wait_set                   = false;
    static constexpr bool has_native_condvar             = true;   // pthread_cond_t
    static constexpr bool has_native_work_queue          = true;   // work_queue() LPWORK/HPWORK
    static constexpr bool has_isr_work_queue_submit      = false;  // slot bookkeeping uses a mutex
    static constexpr bool has_native_memory_pool         = false;
    static constexpr bool has_native_stream_buffer       = false;
    static constexpr bool has_isr_stream_buffer          = false;
    static constexpr bool has_native_message_buffer      = false;
    static constexpr bool has_isr_message_buffer         = false;
    static constexpr bool has_native_rwlock              = true;  // pthread_rwlock_t
    static constexpr bool has_spinlock                   = false;
    static constexpr bool has_barrier                    = true;  // pthread_barrier_t
    static constexpr bool has_monotonic_clock            = true;
    static constexpr bool has_system_clock               = true;
    static constexpr bool has_high_resolution            = true;
};

/// @brief Micrium µC/OS-III capability flags.
template<>
struct capabilities<backend_micrium> : detail::capability_extensions<backend_micrium>
{
    static constexpr bool has_recursive_mutex            = true;
    static constexpr bool has_timed_mutex                = true;
    static constexpr bool has_priority_inheritance       = true;  // OS_MUTEX_Create uses PI
    static constexpr bool has_isr_semaphore              = true;
    static constexpr bool has_timed_semaphore            = true;
    static constexpr bool has_thread_affinity            = false;
    static constexpr bool has_timed_join                 = false;
    static constexpr bool has_thread_suspend_resume      = false;
    static constexpr bool has_thread_local_data          = true;
    static constexpr bool has_dynamic_thread_priority    = true;  // OSTaskChangePrio
    static constexpr bool has_task_notification          = false;
    static constexpr bool has_stack_overflow_detection   = false;
    static constexpr bool has_cpu_load_stats             = false;
    static constexpr bool has_isr_queue                  = true;
    static constexpr bool has_timed_queue                = true;
    static constexpr bool has_timer                      = true;
    static constexpr bool has_periodic_timer             = true;
    static constexpr bool timer_callbacks_may_run_in_isr = false;
    static constexpr bool has_native_event_flags         = true;
    static constexpr bool has_isr_event_flags            = true;
    static constexpr bool has_timed_event_flags          = true;
    static constexpr bool has_wait_set                   = false;
    static constexpr bool has_native_condvar             = false;
    static constexpr bool has_native_work_queue          = false;
    static constexpr bool has_isr_work_queue_submit      = false;
    static constexpr bool has_native_memory_pool         = false;  // shared bitmap allocator
    static constexpr bool has_native_stream_buffer       = false;
    static constexpr bool has_isr_stream_buffer          = false;
    static constexpr bool has_native_message_buffer      = false;
    static constexpr bool has_isr_message_buffer         = false;
    static constexpr bool has_native_rwlock              = false;
    static constexpr bool has_spinlock                   = false;
    static constexpr bool has_barrier                    = true;  // shared emulated barrier
    static constexpr bool has_monotonic_clock            = true;
    static constexpr bool has_system_clock               = false;
    static constexpr bool has_high_resolution            = false;
};

/// @brief ChibiOS/RT capability flags.
template<>
struct capabilities<backend_chibios> : detail::capability_extensions<backend_chibios>
{
    static constexpr bool has_recursive_mutex            = false;  // ChibiOS mutexes are non-recursive
    static constexpr bool has_timed_mutex                = false;  // lock or try-lock only
    static constexpr bool has_priority_inheritance       = true;   // chMtxLock uses PI by design
    static constexpr bool has_isr_semaphore              = true;
    static constexpr bool has_timed_semaphore            = true;
    static constexpr bool has_thread_affinity            = false;
    static constexpr bool has_timed_join                 = false;
    static constexpr bool has_thread_suspend_resume      = false;
    static constexpr bool has_thread_local_data          = true;
    static constexpr bool has_dynamic_thread_priority    = true;  // chThdSetPriority
    static constexpr bool has_task_notification          = false;
    static constexpr bool has_stack_overflow_detection   = false;
    static constexpr bool has_cpu_load_stats             = false;
    static constexpr bool has_isr_queue                  = true;
    static constexpr bool has_timed_queue                = true;
    static constexpr bool has_timer                      = true;
    static constexpr bool has_periodic_timer             = true;
    static constexpr bool timer_callbacks_may_run_in_isr = true;
    static constexpr bool has_native_event_flags         = true;
    static constexpr bool has_isr_event_flags            = true;
    static constexpr bool has_timed_event_flags          = true;
    static constexpr bool has_wait_set                   = false;
    static constexpr bool has_native_condvar             = true;  // chCondInit
    static constexpr bool has_native_work_queue          = false;
    static constexpr bool has_isr_work_queue_submit      = false;
    static constexpr bool has_native_memory_pool         = false;  // shared bitmap allocator
    static constexpr bool has_native_stream_buffer       = false;
    static constexpr bool has_isr_stream_buffer          = false;
    static constexpr bool has_native_message_buffer      = false;
    static constexpr bool has_isr_message_buffer         = false;
    static constexpr bool has_native_rwlock              = false;
    static constexpr bool has_spinlock                   = false;
    static constexpr bool has_barrier                    = true;  // shared emulated barrier
    static constexpr bool has_monotonic_clock            = true;
    static constexpr bool has_system_clock               = false;
    static constexpr bool has_high_resolution            = true;
};

/// @brief SEGGER embOS capability flags.
template<>
struct capabilities<backend_embos> : detail::capability_extensions<backend_embos>
{
    static constexpr bool has_recursive_mutex            = true;
    static constexpr bool has_timed_mutex                = true;
    static constexpr bool has_priority_inheritance       = true;  // embOS mutexes use PI by default
    static constexpr bool has_isr_semaphore              = true;
    static constexpr bool has_timed_semaphore            = true;
    static constexpr bool has_thread_affinity            = false;
    static constexpr bool has_timed_join                 = true;  // done semaphore given by the entry trampoline
    static constexpr bool has_thread_suspend_resume      = false;
    static constexpr bool has_thread_local_data          = true;
    static constexpr bool has_dynamic_thread_priority    = true;  // OS_TASK_SetPriority
    static constexpr bool has_task_notification          = true;  // notification word + one reserved OS_TASKEVENT bit
    static constexpr bool has_stack_overflow_detection   = true;  // OS_STACK_CHECK
    static constexpr bool has_cpu_load_stats             = true;  // OS_GetTaskLoad
    static constexpr bool has_isr_queue                  = true;
    static constexpr bool has_timed_queue                = true;
    static constexpr bool has_timer                      = true;
    static constexpr bool has_periodic_timer             = true;
    static constexpr bool timer_callbacks_may_run_in_isr = false;
    static constexpr bool has_native_event_flags         = true;
    static constexpr bool has_isr_event_flags            = true;
    static constexpr bool has_timed_event_flags          = true;
    static constexpr bool has_wait_set                   = false;
    static constexpr bool has_native_condvar             = false;
    static constexpr bool has_native_work_queue          = false;
    static constexpr bool has_isr_work_queue_submit      = false;
    static constexpr bool has_native_memory_pool         = false;  // shared bitmap allocator
    static constexpr bool has_native_stream_buffer       = false;
    static constexpr bool has_isr_stream_buffer          = false;
    static constexpr bool has_native_message_buffer      = false;
    static constexpr bool has_isr_message_buffer         = false;
    static constexpr bool has_native_rwlock              = false;
    static constexpr bool has_spinlock                   = false;
    static constexpr bool has_barrier                    = true;  // shared emulated barrier
    static constexpr bool has_monotonic_clock            = true;
    static constexpr bool has_system_clock               = false;
    static constexpr bool has_high_resolution            = true;
};

/// @brief QNX Neutrino capability flags.
template<>
struct capabilities<backend_qnx> : detail::capability_extensions<backend_qnx>
{
    static constexpr bool has_recursive_mutex            = true;
    static constexpr bool has_timed_mutex                = true;
    static constexpr bool has_priority_inheritance       = true;  // PTHREAD_PRIO_INHERIT
    static constexpr bool has_isr_semaphore              = false;
    static constexpr bool has_timed_semaphore            = true;
    static constexpr bool has_thread_affinity            = true;  // ThreadCtl runmask
    static constexpr bool has_timed_join                 = true;  // pthread_timedjoin_monotonic
    static constexpr bool has_thread_suspend_resume      = false;
    static constexpr bool has_thread_local_data          = true;
    static constexpr bool has_dynamic_thread_priority    = true;  // pthread_setschedparam
    static constexpr bool has_task_notification          = false;
    static constexpr bool has_stack_overflow_detection   = false;
    static constexpr bool has_cpu_load_stats             = false;
    static constexpr bool has_isr_queue                  = false;
    static constexpr bool has_timed_queue                = true;
    static constexpr bool has_timer                      = true;
    static constexpr bool has_periodic_timer             = true;
    static constexpr bool timer_callbacks_may_run_in_isr = false;
    static constexpr bool has_native_event_flags         = false;  // condvar-based
    static constexpr bool has_isr_event_flags            = false;
    static constexpr bool has_timed_event_flags          = true;
    static constexpr bool has_wait_set                   = false;
    static constexpr bool has_native_condvar             = true;  // pthread_cond_t
    static constexpr bool has_native_work_queue          = false;
    static constexpr bool has_isr_work_queue_submit      = false;
    static constexpr bool has_native_memory_pool         = false;
    static constexpr bool has_native_stream_buffer       = false;
    static constexpr bool has_isr_stream_buffer          = false;
    static constexpr bool has_native_message_buffer      = false;
    static constexpr bool has_isr_message_buffer         = false;
    static constexpr bool has_native_rwlock              = true;  // pthread_rwlock_t
    static constexpr bool has_spinlock                   = false;
    static constexpr bool has_barrier                    = true;  // pthread_barrier_t
    static constexpr bool has_monotonic_clock            = true;
    static constexpr bool has_system_clock               = true;
    static constexpr bool has_high_resolution            = true;
};

/// @brief CMSIS-RTOS v1 capability flags.
template<>
struct capabilities<backend_cmsis_rtos> : detail::capability_extensions<backend_cmsis_rtos>
{
    static constexpr bool has_recursive_mutex            = true;  // osMutexRecursive attr
    static constexpr bool has_timed_mutex                = true;  // osMutexWait with timeout
    static constexpr bool has_priority_inheritance       = true;  // osMutexPrioInherit attr
    static constexpr bool has_isr_semaphore              = true;  // osSemaphoreRelease from ISR
    static constexpr bool has_timed_semaphore            = true;
    static constexpr bool has_thread_affinity            = false;
    static constexpr bool has_timed_join                 = false;
    static constexpr bool has_thread_suspend_resume      = false;
    static constexpr bool has_thread_local_data          = true;
    static constexpr bool has_dynamic_thread_priority    = true;  // osThreadSetPriority
    static constexpr bool has_task_notification          = false;
    static constexpr bool has_stack_overflow_detection   = false;
    static constexpr bool has_cpu_load_stats             = false;
    static constexpr bool has_isr_queue                  = true;  // osMessagePut from ISR
    static constexpr bool has_timed_queue                = true;
    static constexpr bool has_timer                      = true;
    static constexpr bool has_periodic_timer             = true;
    static constexpr bool timer_callbacks_may_run_in_isr = false;
    static constexpr bool has_native_event_flags         = false;  // osSignal is per-thread
    static constexpr bool has_isr_event_flags            = true;   // emulated via semaphore_give_isr
    static constexpr bool has_timed_event_flags          = true;
    static constexpr bool has_wait_set                   = false;
    static constexpr bool has_native_condvar             = false;
    static constexpr bool has_native_work_queue          = false;
    static constexpr bool has_isr_work_queue_submit      = false;
    static constexpr bool has_native_memory_pool         = true;  // osPoolCreate
    static constexpr bool has_native_stream_buffer       = false;
    static constexpr bool has_isr_stream_buffer          = false;
    static constexpr bool has_native_message_buffer      = false;
    static constexpr bool has_isr_message_buffer         = false;
    static constexpr bool has_native_rwlock              = false;
    static constexpr bool has_spinlock                   = false;
    static constexpr bool has_barrier                    = true;  // shared emulated barrier
    static constexpr bool has_monotonic_clock            = true;  // osKernelSysTick
    static constexpr bool has_system_clock               = false;
    static constexpr bool has_high_resolution            = false;
};

/// @brief CMSIS-RTOS2 (v2) capability flags.
template<>
struct capabilities<backend_cmsis_rtos2> : detail::capability_extensions<backend_cmsis_rtos2>
{
    static constexpr bool has_recursive_mutex            = true;  // osMutexRecursive
    static constexpr bool has_timed_mutex                = true;  // osMutexAcquire with timeout
    static constexpr bool has_priority_inheritance       = true;  // osMutexPrioInherit attr
    static constexpr bool has_isr_semaphore              = true;  // osSemaphoreRelease from ISR
    static constexpr bool has_timed_semaphore            = true;
    static constexpr bool has_thread_affinity            = false;
    static constexpr bool has_timed_join                 = false;  // osThreadJoin has no timeout
    static constexpr bool has_thread_suspend_resume      = false;
    static constexpr bool has_thread_local_data          = true;
    static constexpr bool has_dynamic_thread_priority    = true;  // osThreadSetPriority
    static constexpr bool has_task_notification          = false;
    static constexpr bool has_stack_overflow_detection   = false;
    static constexpr bool has_cpu_load_stats             = false;
    static constexpr bool has_isr_queue                  = true;  // osMessageQueuePut from ISR
    static constexpr bool has_timed_queue                = true;
    static constexpr bool has_timer                      = true;
    static constexpr bool has_periodic_timer             = true;
    static constexpr bool timer_callbacks_may_run_in_isr = false;
    static constexpr bool has_native_event_flags         = true;  // osEventFlags*
    static constexpr bool has_isr_event_flags            = true;  // osEventFlagsSet from ISR
    static constexpr bool has_timed_event_flags          = true;
    static constexpr bool has_wait_set                   = false;
    static constexpr bool has_native_condvar             = false;
    static constexpr bool has_native_work_queue          = false;
    static constexpr bool has_isr_work_queue_submit      = false;
    static constexpr bool has_native_memory_pool         = true;  // osMemoryPool*
    static constexpr bool has_native_stream_buffer       = false;
    static constexpr bool has_isr_stream_buffer          = false;
    static constexpr bool has_native_message_buffer      = false;
    static constexpr bool has_isr_message_buffer         = false;
    static constexpr bool has_native_rwlock              = false;
    static constexpr bool has_spinlock                   = false;
    static constexpr bool has_barrier                    = true;  // shared emulated barrier
    static constexpr bool has_monotonic_clock            = true;  // osKernelGetTickCount
    static constexpr bool has_system_clock               = false;
    static constexpr bool has_high_resolution            = false;
};

/// @} // osal_capabilities

}  // namespace microsal

#endif  // MICROSAL_CAPABILITIES_HPP
