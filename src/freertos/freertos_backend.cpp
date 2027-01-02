// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file freertos_backend.cpp
/// @brief FreeRTOS implementation of all OSAL C-linkage functions
/// @details Maps every osal_* function to the corresponding FreeRTOS API.
///
///          Minimum required version: FreeRTOS 10.x
///          The backend uses static allocation APIs (xTaskCreateStatic,
///          xSemaphoreCreateMutexStatic, xEventGroupCreateStatic, etc.)
///          that require configSUPPORT_STATIC_ALLOCATION == 1.  These APIs
///          are stable across the entire 10.x and 11.x series.
///
///          FreeRTOS header requirements (ensure your include path provides):
///          - FreeRTOS.h
///          - task.h, semphr.h, queue.h, timers.h, event_groups.h
///
///          Static allocation strategy:
///          - All primitives use the *Static family (xTaskCreateStatic,
///            xSemaphoreCreateMutexStatic, etc.).  This requires
///            configSUPPORT_STATIC_ALLOCATION == 1 in FreeRTOSConfig.h.
///          - Dynamic allocation paths are provided under
///            OSAL_FREERTOS_DYNAMIC_ALLOC for completeness but are NOT
///            recommended for MISRA/safety use.
///
#ifndef OSAL_BACKEND_FREERTOS
#define OSAL_BACKEND_FREERTOS
#endif
#include <microsal/microsal.hpp>

// Pull in FreeRTOS headers.  These must be on the include path.
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"
#include "queue.h"
#include "timers.h"
#include "event_groups.h"
#include "stream_buffer.h"
#include "message_buffer.h"

#include "../common/priority_mapping.hpp"
#include "../common/tick_extender.hpp"
#include "tick_count.hpp"

#include <cassert>
#include <atomic>
#include <cstring>
#include <memory>
#include <new>

#if defined(OSAL_FREERTOS_DYNAMIC_ALLOC)
#if !defined(configSUPPORT_DYNAMIC_ALLOCATION) || (configSUPPORT_DYNAMIC_ALLOCATION != 1)
#error "MicrOSAL FreeRTOS backend with OSAL_FREERTOS_DYNAMIC_ALLOC requires configSUPPORT_DYNAMIC_ALLOCATION == 1."
#endif
#else
#if !defined(configSUPPORT_STATIC_ALLOCATION) || (configSUPPORT_STATIC_ALLOCATION != 1)
#error "MicrOSAL FreeRTOS backend requires configSUPPORT_STATIC_ALLOCATION == 1 for its static object pools."
#endif
#endif

#if !defined(configUSE_MUTEXES) || (configUSE_MUTEXES != 1)
#error "MicrOSAL FreeRTOS backend requires configUSE_MUTEXES == 1."
#endif

#if !defined(configUSE_RECURSIVE_MUTEXES) || (configUSE_RECURSIVE_MUTEXES != 1)
#error "MicrOSAL FreeRTOS backend requires configUSE_RECURSIVE_MUTEXES == 1."
#endif

#if !defined(configUSE_COUNTING_SEMAPHORES) || (configUSE_COUNTING_SEMAPHORES != 1)
#error "MicrOSAL FreeRTOS backend requires configUSE_COUNTING_SEMAPHORES == 1."
#endif

#if !defined(configUSE_TIMERS) || (configUSE_TIMERS != 1)
#error "MicrOSAL FreeRTOS backend requires configUSE_TIMERS == 1."
#endif

#if !defined(INCLUDE_xTimerPendFunctionCall) || (INCLUDE_xTimerPendFunctionCall != 1)
#error "MicrOSAL FreeRTOS backend requires INCLUDE_xTimerPendFunctionCall == 1 for timer deletion completion."
#endif

#if !defined(INCLUDE_xTaskGetSchedulerState) || (INCLUDE_xTaskGetSchedulerState != 1)
#error "MicrOSAL FreeRTOS backend requires INCLUDE_xTaskGetSchedulerState == 1 for timer deletion context checks."
#endif

#if !defined(configUSE_EVENT_GROUPS) || (configUSE_EVENT_GROUPS != 1)
#error "MicrOSAL FreeRTOS backend requires configUSE_EVENT_GROUPS == 1."
#endif

#if !defined(configUSE_TASK_NOTIFICATIONS) || (configUSE_TASK_NOTIFICATIONS != 1)
#error "MicrOSAL FreeRTOS backend requires configUSE_TASK_NOTIFICATIONS == 1."
#endif

static_assert(configMAX_PRIORITIES >= 2, "MicrOSAL FreeRTOS backend requires configMAX_PRIORITIES >= 2.");
static_assert(configTICK_RATE_HZ > 0, "MicrOSAL FreeRTOS backend requires configTICK_RATE_HZ > 0.");
#if defined(configTICK_TYPE_WIDTH_IN_BITS)
static_assert(microsal::EVENT_BITS_MAX == (configTICK_TYPE_WIDTH_IN_BITS == TICK_TYPE_WIDTH_16_BITS   ? 8U
                                           : configTICK_TYPE_WIDTH_IN_BITS == TICK_TYPE_WIDTH_32_BITS ? 24U
                                                                                                      : 32U),
              "OSAL_CFG_NATIVE_TICK_BITS must match the FreeRTOS event group width.");
#else
static_assert(microsal::EVENT_BITS_MAX == (configUSE_16_BIT_TICKS ? 8U : 24U),
              "OSAL_CFG_NATIVE_TICK_BITS must match configUSE_16_BIT_TICKS.");
#endif

// ---------------------------------------------------------------------------
// Internal helpers
// ---------------------------------------------------------------------------

namespace
{
constexpr UBaseType_t osal_to_freertos_priority(microsal::priority_t p) noexcept
{
    // FreeRTOS priority range: 0 (idle) to configMAX_PRIORITIES-1; out-of-range input clamps.
    constexpr int fr_max = static_cast<int>(configMAX_PRIORITIES) - 1;
    return static_cast<UBaseType_t>(microsal::detail::osal_priority_to_step(p, fr_max));
}

constexpr TickType_t to_freertos_ticks(microsal::tick_t t) noexcept
{
    if (t == microsal::WAIT_FOREVER)
    {
        return portMAX_DELAY;
    }
    return static_cast<TickType_t>(
        t);  // NOLINT(bugprone-narrowing-conversions,cppcoreguidelines-narrowing-conversions)
}

constexpr microsal::result wait_result(BaseType_t rc, microsal::tick_t timeout) noexcept
{
    if (rc == pdTRUE)
    {
        return microsal::ok();
    }
    return timeout == microsal::NO_WAIT ? microsal::error_code::would_block : microsal::error_code::timeout;
}

constexpr microsal::priority_t freertos_to_osal_priority(UBaseType_t priority) noexcept
{
    constexpr int fr_max = static_cast<int>(configMAX_PRIORITIES) - 1;
    if (priority > static_cast<UBaseType_t>(fr_max))
    {
        priority = static_cast<UBaseType_t>(fr_max);
    }
    return microsal::detail::step_to_osal_priority(static_cast<int>(priority), fr_max);
}
}  // namespace

// ---------------------------------------------------------------------------
// Timer callback pair pool (used in both static and dynamic allocation modes)
// ---------------------------------------------------------------------------
#ifndef OSAL_FREERTOS_MAX_TIMERS
#define OSAL_FREERTOS_MAX_TIMERS 8
#endif

static_assert(OSAL_FREERTOS_MAX_TIMERS > 0, "OSAL_FREERTOS_MAX_TIMERS must be > 0.");

namespace
{
struct fr_cb_pair
{
    osal_timer_callback_t fn{nullptr};
    void*                 a{nullptr};
    bool                  used{false};
    std::atomic<bool>     suppress{false};
};
fr_cb_pair fr_cb_pairs[OSAL_FREERTOS_MAX_TIMERS];

void fr_timer_fence(SemaphoreHandle_t done) noexcept
{
    const auto signal_done = [](void* sem, std::uint32_t)
    { (void)xSemaphoreGive(static_cast<SemaphoreHandle_t>(sem)); };
    while (xTimerPendFunctionCall(signal_done, done, 0U, portMAX_DELAY) != pdPASS)
    {
    }
    while (xSemaphoreTake(done, portMAX_DELAY) != pdTRUE)
    {
    }
}
}  // namespace

// ---------------------------------------------------------------------------
// Static kernel-object pools (FreeRTOS static allocation)
// ---------------------------------------------------------------------------
// These pools allow multiple concurrent objects to be created without heap.
// Adjust pool sizes via macros before including this file if needed.

#if !defined(OSAL_FREERTOS_DYNAMIC_ALLOC)

#ifndef OSAL_FREERTOS_MAX_MUTEXES
#define OSAL_FREERTOS_MAX_MUTEXES 16
#endif
#ifndef OSAL_FREERTOS_MAX_SEMAPHORES
#define OSAL_FREERTOS_MAX_SEMAPHORES 16
#endif
#ifndef OSAL_FREERTOS_MAX_QUEUES
#define OSAL_FREERTOS_MAX_QUEUES 8
#endif
#ifndef OSAL_FREERTOS_MAX_TIMERS
#define OSAL_FREERTOS_MAX_TIMERS 8
#endif
#ifndef OSAL_FREERTOS_MAX_EVENT_GROUPS
#define OSAL_FREERTOS_MAX_EVENT_GROUPS 8
#endif
#ifndef OSAL_FREERTOS_MAX_MESSAGE_BUFFERS
#define OSAL_FREERTOS_MAX_MESSAGE_BUFFERS 8
#endif
#ifndef OSAL_FREERTOS_MAX_THREADS
#define OSAL_FREERTOS_MAX_THREADS 8
#endif

static_assert(OSAL_FREERTOS_MAX_MUTEXES > 0, "OSAL_FREERTOS_MAX_MUTEXES must be > 0.");
static_assert(OSAL_FREERTOS_MAX_SEMAPHORES > 0, "OSAL_FREERTOS_MAX_SEMAPHORES must be > 0.");
static_assert(OSAL_FREERTOS_MAX_QUEUES > 0, "OSAL_FREERTOS_MAX_QUEUES must be > 0.");
static_assert(OSAL_FREERTOS_MAX_TIMERS > 0, "OSAL_FREERTOS_MAX_TIMERS must be > 0.");
static_assert(OSAL_FREERTOS_MAX_EVENT_GROUPS > 0, "OSAL_FREERTOS_MAX_EVENT_GROUPS must be > 0.");
static_assert(OSAL_FREERTOS_MAX_MESSAGE_BUFFERS > 0, "OSAL_FREERTOS_MAX_MESSAGE_BUFFERS must be > 0.");
static_assert(OSAL_FREERTOS_MAX_THREADS > 0, "OSAL_FREERTOS_MAX_THREADS must be > 0.");

namespace
{
struct fr_mutex_ctx
{
    SemaphoreHandle_t sem{nullptr};
    bool              recursive{false};
    StaticSemaphore_t storage{};
};
fr_mutex_ctx fr_mutex_pool[OSAL_FREERTOS_MAX_MUTEXES];
bool         fr_mutex_used[OSAL_FREERTOS_MAX_MUTEXES];

StaticSemaphore_t fr_sem_pool[OSAL_FREERTOS_MAX_SEMAPHORES];
bool              fr_sem_used[OSAL_FREERTOS_MAX_SEMAPHORES];

StaticQueue_t fr_queue_pool[OSAL_FREERTOS_MAX_QUEUES];
bool          fr_queue_used[OSAL_FREERTOS_MAX_QUEUES];

StaticTimer_t fr_timer_pool[OSAL_FREERTOS_MAX_TIMERS];
bool          fr_timer_used[OSAL_FREERTOS_MAX_TIMERS];

StaticEventGroup_t fr_event_pool[OSAL_FREERTOS_MAX_EVENT_GROUPS];
bool               fr_event_used[OSAL_FREERTOS_MAX_EVENT_GROUPS];

// FreeRTOS message buffers use StaticStreamBuffer_t for their control blocks.
StaticStreamBuffer_t fr_mbuf_pool[OSAL_FREERTOS_MAX_MESSAGE_BUFFERS];
bool                 fr_mbuf_used[OSAL_FREERTOS_MAX_MESSAGE_BUFFERS];

template<typename T, std::size_t N>
T* fr_pool_acquire(T (&pool)[N], bool (&used)[N]) noexcept
{
    taskENTER_CRITICAL();
    for (std::size_t i = 0U; i < N; ++i)
    {
        if (!used[i])
        {
            used[i] = true;
            taskEXIT_CRITICAL();
            return &pool[i];
        }
    }
    taskEXIT_CRITICAL();
    return nullptr;
}

template<typename T, std::size_t N>
void fr_pool_release(T (&pool)[N], bool (&used)[N], T* p) noexcept
{
    taskENTER_CRITICAL();
    for (std::size_t i = 0U; i < N; ++i)
    {
        if (&pool[i] == p)
        {
            used[i] = false;
            taskEXIT_CRITICAL();
            return;
        }
    }
    taskEXIT_CRITICAL();
}
}  // namespace

#endif  // !OSAL_FREERTOS_DYNAMIC_ALLOC

#if defined(OSAL_FREERTOS_DYNAMIC_ALLOC)
struct fr_mutex_ctx
{
    SemaphoreHandle_t sem{nullptr};
    bool              recursive{false};
};
#endif

// ---------------------------------------------------------------------------
// Thread join context
// ---------------------------------------------------------------------------
/// @brief Per-thread context backing join/detach semantics for FreeRTOS tasks.
struct fr_thread_ctx_t
{
    void (*user_entry)(void*){nullptr};   ///< Original OSAL entry function.
    void*             user_arg{nullptr};  ///< Original argument.
    TaskHandle_t      task{nullptr};      ///< Native FreeRTOS task handle.
    SemaphoreHandle_t done_sem{nullptr};  ///< Signalled when entry returns.
#if !defined(OSAL_FREERTOS_DYNAMIC_ALLOC)
    StaticSemaphore_t done_sem_storage{};  ///< Static storage for join semaphore.
#endif
    std::atomic<bool>     finished{false};  ///< Task entry has returned.
    std::atomic<bool>     detached{false};  ///< Handle no longer owns cleanup.
    std::atomic<unsigned> owners{2U};       ///< Handle and task each own a reference.
};

#if !defined(OSAL_FREERTOS_DYNAMIC_ALLOC)
namespace
{
fr_thread_ctx_t  fr_thread_ctx_pool[OSAL_FREERTOS_MAX_THREADS];
std::atomic_bool fr_thread_ctx_used[OSAL_FREERTOS_MAX_THREADS];

fr_thread_ctx_t* fr_thread_ctx_acquire() noexcept
{
    for (std::size_t i = 0U; i < OSAL_FREERTOS_MAX_THREADS; ++i)
    {
        if (!fr_thread_ctx_used[i].exchange(true, std::memory_order_acq_rel))
        {
            return &fr_thread_ctx_pool[i];
        }
    }
    return nullptr;
}

void fr_thread_ctx_release(fr_thread_ctx_t* ctx) noexcept
{
    for (std::size_t i = 0U; i < OSAL_FREERTOS_MAX_THREADS; ++i)
    {
        if (&fr_thread_ctx_pool[i] == ctx)
        {
            fr_thread_ctx_used[i].store(false, std::memory_order_release);
            return;
        }
    }
}
}  // namespace
#endif

namespace
{
void fr_thread_ctx_destroy(fr_thread_ctx_t* ctx) noexcept
{
    if (ctx == nullptr)
    {
        return;
    }

    if (ctx->done_sem != nullptr)
    {
        vSemaphoreDelete(ctx->done_sem);
        ctx->done_sem = nullptr;
    }

#if defined(OSAL_FREERTOS_DYNAMIC_ALLOC)
    delete ctx;
#else
    fr_thread_ctx_release(ctx);
#endif
}

void fr_thread_ctx_release_owner(fr_thread_ctx_t* ctx, unsigned count = 1U) noexcept
{
    if (ctx->owners.fetch_sub(count, std::memory_order_acq_rel) == count)
    {
        fr_thread_ctx_destroy(ctx);
    }
}

fr_thread_ctx_t* fr_thread_ctx_from_handle(microsal::active_traits::thread_handle_t* handle) noexcept
{
    if (handle == nullptr || handle->native == nullptr)
    {
        return nullptr;
    }
    return static_cast<fr_thread_ctx_t*>(handle->native);
}

const fr_thread_ctx_t* fr_thread_ctx_from_handle(const microsal::active_traits::thread_handle_t* handle) noexcept
{
    if (handle == nullptr || handle->native == nullptr)
    {
        return nullptr;
    }
    return static_cast<const fr_thread_ctx_t*>(handle->native);
}

TaskHandle_t fr_task_from_handle(microsal::active_traits::thread_handle_t* handle) noexcept
{
    auto* ctx = fr_thread_ctx_from_handle(handle);
    if (ctx == nullptr || ctx->finished.load(std::memory_order_acquire))
    {
        return nullptr;
    }
    return ctx->task;
}

TaskHandle_t fr_task_from_handle(const microsal::active_traits::thread_handle_t* handle) noexcept
{
    auto* ctx = fr_thread_ctx_from_handle(handle);
    if (ctx == nullptr || ctx->finished.load(std::memory_order_acquire))
    {
        return nullptr;
    }
    return ctx->task;
}

// Joinable tasks park here until join or detach can synchronously delete the native task.
void fr_thread_wrapper_fn(void* arg) noexcept
{
    auto* ctx = static_cast<fr_thread_ctx_t*>(arg);
    ctx->user_entry(ctx->user_arg);

    taskENTER_CRITICAL();
    ctx->finished.store(true, std::memory_order_release);

    if (ctx->detached.load(std::memory_order_acquire))
    {
        fr_thread_ctx_release_owner(ctx);
        taskEXIT_CRITICAL();
        vTaskDelete(nullptr);
    }
    else
    {
        (void)xSemaphoreGive(ctx->done_sem);
        taskEXIT_CRITICAL();
        // Self-deletion defers TCB reclamation to idle, so join could otherwise
        // return while FreeRTOS still references the caller's static stack.
        // The joiner (or a late detacher) deletes this task synchronously.
        for (;;)
        {
            (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        }
    }
}
}  // namespace

// ---------------------------------------------------------------------------
// Clock
// ---------------------------------------------------------------------------

namespace
{
// Extends the kernel tick count with its tick-overflow counter so the OSAL clocks do not wrap with TickType_t
// (about 49.7 days for 32-bit ticks at 1 kHz). vTaskSetTimeOutState() samples both under one critical section, so,
// like xTaskGetTickCount(), this must not be called from an ISR.
template<typename Tick = TickType_t>
std::uint64_t extended_tick_count() noexcept
{
    if constexpr (sizeof(Tick) >= sizeof(std::uint64_t))
    {
        return static_cast<std::uint64_t>(xTaskGetTickCount());
    }
    else
    {
        TimeOut_t sample{};
        if constexpr (sizeof(Tick) + sizeof(sample.xOverflowCount) < sizeof(std::uint64_t))
        {
            // Keep the kernel snapshot and epoch update in the same order across tasks.
            static std::uint64_t previous{};
            taskENTER_CRITICAL();
            vTaskSetTimeOutState(&sample);
            const auto now = microsal::detail::freertos_ticks(sample.xTimeOnEntering, sample.xOverflowCount, previous);
            previous       = now;
            taskEXIT_CRITICAL();
            return now;
        }
        vTaskSetTimeOutState(&sample);
        return microsal::detail::freertos_ticks(sample.xTimeOnEntering, sample.xOverflowCount, 0U);
    }
}
}  // namespace

extern "C"
{
    // Scales the overflow-extended tick count by configTICK_RATE_HZ; task context only.
    std::int64_t osal_clock_monotonic_ms() noexcept
    {
        return microsal::detail::ticks_to_ms(extended_tick_count(), configTICK_RATE_HZ);
    }

    // FreeRTOS has no real-time wall clock; delegates to osal_clock_monotonic_ms().
    std::int64_t osal_clock_system_ms() noexcept
    {
        // FreeRTOS does not have a system (wall) clock; fall back to monotonic.
        return osal_clock_monotonic_ms();
    }

    // Returns the overflow-extended tick count truncated to microsal::tick_t; task context only.
    microsal::tick_t osal_clock_ticks() noexcept
    {
        return static_cast<microsal::tick_t>(extended_tick_count());
    }

    // Computed as 1,000,000 / configTICK_RATE_HZ.
    std::uint32_t osal_clock_tick_period_us() noexcept
    {
        return static_cast<std::uint32_t>(1'000'000U / configTICK_RATE_HZ);
    }

    // ---------------------------------------------------------------------------
    // Thread (Task)
    // ---------------------------------------------------------------------------

    // On the static-alloc path the stack buffer must be large enough to hold a
    // StaticTask_t followed by the actual stack words.  On the dynamic-alloc path
    // (OSAL_FREERTOS_DYNAMIC_ALLOC) a heap-allocated join context is created and
    // the provided stack is ignored.
    microsal::result osal_thread_create(microsal::active_traits::thread_handle_t* handle, void (*entry)(void*),
                                        void* arg, microsal::priority_t priority,
                                        microsal::affinity_t /* affinity — not supported in single-core FreeRTOS */,
                                        void* stack, microsal::stack_size_t stack_bytes, const char* name) noexcept
    {
        assert(handle != nullptr);
        assert(entry != nullptr);

        if (handle == nullptr || entry == nullptr)
        {
            return microsal::error_code::invalid_argument;
        }

        const UBaseType_t fr_prio = osal_to_freertos_priority(priority);
        fr_thread_ctx_t*  ctx     = nullptr;
        TaskHandle_t      th      = nullptr;

#if defined(OSAL_FREERTOS_DYNAMIC_ALLOC)
        if (stack_bytes < microsal::active_traits::default_stack_bytes)
        {
            return microsal::error_code::invalid_argument;
        }

        const std::uint32_t stack_words = static_cast<std::uint32_t>(stack_bytes / sizeof(StackType_t));

        ctx = new (std::nothrow) fr_thread_ctx_t{};
        if (ctx == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }
        ctx->done_sem = xSemaphoreCreateBinary();
        if (ctx->done_sem == nullptr)
        {
            delete ctx;
            return microsal::error_code::out_of_resources;
        }

        ctx->user_entry = entry;
        ctx->user_arg   = arg;

        const BaseType_t rc = xTaskCreate(fr_thread_wrapper_fn, (name != nullptr) ? name : "osal",
                                          static_cast<configSTACK_DEPTH_TYPE>(stack_words), ctx, fr_prio, &th);
        if (rc != pdPASS || th == nullptr)
        {
            fr_thread_ctx_destroy(ctx);
            return microsal::error_code::out_of_resources;
        }
#else
        if (stack == nullptr || stack_bytes <= sizeof(StaticTask_t))
        {
            return microsal::error_code::invalid_argument;
        }

        ctx = fr_thread_ctx_acquire();
        if (ctx == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }

        ctx->user_entry = entry;
        ctx->user_arg   = arg;
        ctx->task       = nullptr;
        ctx->done_sem   = nullptr;
        ctx->finished.store(false, std::memory_order_release);
        ctx->detached.store(false, std::memory_order_release);
        ctx->owners.store(2U, std::memory_order_release);

        ctx->done_sem = xSemaphoreCreateBinaryStatic(&ctx->done_sem_storage);
        if (ctx->done_sem == nullptr)
        {
            fr_thread_ctx_destroy(ctx);
            return microsal::error_code::out_of_resources;
        }

        void*       tcb_storage = stack;
        std::size_t remaining   = stack_bytes;
        if (std::align(alignof(StaticTask_t), sizeof(StaticTask_t), tcb_storage, remaining) == nullptr)
        {
            fr_thread_ctx_destroy(ctx);
            return microsal::error_code::invalid_argument;
        }

        auto* tcb           = static_cast<StaticTask_t*>(tcb_storage);
        void* stack_storage = static_cast<std::uint8_t*>(tcb_storage) + sizeof(StaticTask_t);
        remaining -= sizeof(StaticTask_t);
        if (std::align(alignof(StackType_t), sizeof(StackType_t), stack_storage, remaining) == nullptr)
        {
            fr_thread_ctx_destroy(ctx);
            return microsal::error_code::invalid_argument;
        }

        auto*               stk        = static_cast<StackType_t*>(stack_storage);
        const std::uint32_t real_words =  // NOLINT(cppcoreguidelines-init-variables)
            static_cast<std::uint32_t>(remaining / sizeof(StackType_t));

        th = xTaskCreateStatic(fr_thread_wrapper_fn, (name != nullptr) ? name : "osal", real_words, ctx, fr_prio, stk,
                               tcb);
        if (th == nullptr)
        {
            fr_thread_ctx_destroy(ctx);
            return microsal::error_code::out_of_resources;
        }
#endif

        ctx->task      = th;
        handle->native = static_cast<void*>(ctx);
        return microsal::ok();
    }

    // Waits for entry completion, then synchronously deletes the parked native
    // task before releasing its context and caller-owned static stack storage.
    static bool worker_is_current(microsal::active_traits::thread_handle_t* h) noexcept
    {
#if INCLUDE_xTaskGetCurrentTaskHandle == 1
        return xTaskGetCurrentTaskHandle() == fr_task_from_handle(h);
#else
        (void)h;
        return false;
#endif
    }

    microsal::result osal_thread_join(microsal::active_traits::thread_handle_t* handle,
                                      microsal::tick_t                          timeout_ticks) noexcept
    {
        auto* ctx = fr_thread_ctx_from_handle(handle);
        if (ctx == nullptr || ctx->detached.load(std::memory_order_acquire))
        {
            return microsal::error_code::not_initialized;
        }
        if (worker_is_current(handle))
        {
            return microsal::error_code::not_supported;
        }

        if (xSemaphoreTake(ctx->done_sem, to_freertos_ticks(timeout_ticks)) != pdTRUE)
        {
            return microsal::error_code::timeout;
        }

        vTaskDelete(ctx->task);
        handle->native = nullptr;
        fr_thread_ctx_release_owner(ctx, 2U);
        return microsal::ok();
    }

    // Deletes an already-completed task synchronously. Otherwise drops the
    // handle's reference and lets the running task reclaim its context on exit.
    microsal::result osal_thread_detach(microsal::active_traits::thread_handle_t* handle) noexcept
    {
        auto* ctx = fr_thread_ctx_from_handle(handle);
        if (ctx == nullptr)
        {
            return microsal::error_code::not_initialized;
        }

        taskENTER_CRITICAL();
        ctx->detached.store(true, std::memory_order_release);
        const bool finished = ctx->finished.load(std::memory_order_acquire);
        taskEXIT_CRITICAL();
        if (finished)
        {
            vTaskDelete(ctx->task);
        }
        handle->native = nullptr;

        fr_thread_ctx_release_owner(ctx, finished ? 2U : 1U);

        return microsal::ok();
    }

    microsal::result osal_thread_set_priority(microsal::active_traits::thread_handle_t* handle,
                                              microsal::priority_t                      priority) noexcept
    {
#if defined(INCLUDE_vTaskPrioritySet) && (INCLUDE_vTaskPrioritySet == 1)
        auto* const task = fr_task_from_handle(handle);
        if (task == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        vTaskPrioritySet(task, osal_to_freertos_priority(priority));
        return microsal::ok();
#else
        (void)handle;
        (void)priority;
        return microsal::error_code::not_supported;
#endif
    }

    // Note: Single-core FreeRTOS does not support affinity; always returns
    // error_code::not_supported.
    microsal::result osal_thread_set_affinity(microsal::active_traits::thread_handle_t* /* handle */,
                                              microsal::affinity_t /* affinity */) noexcept
    {
        return microsal::error_code::not_supported;
    }

    microsal::result osal_thread_get_id(const microsal::active_traits::thread_handle_t* handle,
                                        microsal::thread_id_t*                          out_id) noexcept
    {
        if (out_id == nullptr)
        {
            return microsal::error_code::invalid_argument;
        }

#if defined(INCLUDE_xTaskGetCurrentTaskHandle) && (INCLUDE_xTaskGetCurrentTaskHandle == 1)
        TaskHandle_t task = xTaskGetCurrentTaskHandle();
        if (handle != nullptr)
        {
            task = fr_task_from_handle(handle);
            if (task == nullptr)
            {
                return microsal::error_code::not_initialized;
            }
        }

        *out_id = reinterpret_cast<microsal::thread_id_t>(task);
        return microsal::ok();
#else
        (void)handle;
        *out_id = microsal::INVALID_THREAD_ID;
        return microsal::error_code::not_supported;
#endif
    }

    microsal::result osal_thread_get_priority(const microsal::active_traits::thread_handle_t* handle,
                                              microsal::priority_t*                           out_priority) noexcept
    {
        if (out_priority == nullptr)
        {
            return microsal::error_code::invalid_argument;
        }

#if defined(INCLUDE_uxTaskPriorityGet) && (INCLUDE_uxTaskPriorityGet == 1)
        TaskHandle_t task = nullptr;
        if (handle != nullptr)
        {
            task = fr_task_from_handle(handle);
            if (task == nullptr)
            {
                return microsal::error_code::not_initialized;
            }
        }

        *out_priority = freertos_to_osal_priority(uxTaskPriorityGet(task));
        return microsal::ok();
#else
        (void)handle;
        *out_priority = microsal::PRIORITY_NORMAL;
        return microsal::error_code::not_supported;
#endif
    }

    // Uses the best available FreeRTOS high-water-mark API and
    // converts the returned word count to bytes.
    microsal::result osal_thread_stack_low_watermark_bytes(const microsal::active_traits::thread_handle_t* handle,
                                                           std::size_t* out_bytes) noexcept
    {
        if (out_bytes == nullptr)
        {
            return microsal::error_code::invalid_argument;
        }

#if (defined(INCLUDE_uxTaskGetStackHighWaterMark2) && (INCLUDE_uxTaskGetStackHighWaterMark2 == 1)) || \
    (defined(INCLUDE_uxTaskGetStackHighWaterMark) && (INCLUDE_uxTaskGetStackHighWaterMark == 1))
        TaskHandle_t task = nullptr;
        if (handle != nullptr)
        {
            if (handle->native == nullptr)
            {
                return microsal::error_code::not_initialized;
            }

            auto* const ctx = static_cast<const fr_thread_ctx_t*>(handle->native);
            if (ctx->finished.load(std::memory_order_acquire) || ctx->task == nullptr)
            {
                return microsal::error_code::not_initialized;
            }
            task = ctx->task;
        }

#if defined(INCLUDE_uxTaskGetStackHighWaterMark2) && (INCLUDE_uxTaskGetStackHighWaterMark2 == 1)
        const auto watermark_words = uxTaskGetStackHighWaterMark2(task);
#else
        const auto watermark_words = uxTaskGetStackHighWaterMark(task);
#endif
        *out_bytes = static_cast<std::size_t>(watermark_words) * sizeof(StackType_t);
        return microsal::ok();
#else
        (void)handle;
        *out_bytes = 0U;
        return microsal::error_code::not_supported;
#endif
    }

    // Runtime-stat collection is disabled in the current test config.
    microsal::result osal_thread_execution_time_us(const microsal::active_traits::thread_handle_t* /*handle*/,
                                                   std::int64_t* out_us) noexcept
    {
        if (out_us != nullptr)
        {
            *out_us = 0;
        }
        return microsal::error_code::not_supported;
    }

    // Requires INCLUDE_vTaskSuspend == 1 in FreeRTOSConfig.h.
    microsal::result osal_thread_suspend(microsal::active_traits::thread_handle_t* handle) noexcept
    {
        const TaskHandle_t task = fr_task_from_handle(handle);
        if (task == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
#if defined(INCLUDE_vTaskSuspend) && (INCLUDE_vTaskSuspend == 1)
        vTaskSuspend(task);
        return microsal::ok();
#else
        return microsal::error_code::not_supported;
#endif
    }

    // Requires INCLUDE_vTaskSuspend == 1 in FreeRTOSConfig.h.
    microsal::result osal_thread_resume(microsal::active_traits::thread_handle_t* handle) noexcept
    {
        const TaskHandle_t task = fr_task_from_handle(handle);
        if (task == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
#if defined(INCLUDE_vTaskSuspend) && (INCLUDE_vTaskSuspend == 1)
        vTaskResume(task);
        return microsal::ok();
#else
        return microsal::error_code::not_supported;
#endif
    }

    void osal_thread_yield() noexcept
    {
        taskYIELD();
    }

    // Converts milliseconds to ticks using portTICK_PERIOD_MS; enforces a minimum
    // delay of one tick so the call always yields.
    void osal_thread_sleep_ms(std::uint32_t ms) noexcept
    {
        const TickType_t ticks = static_cast<TickType_t>(ms / portTICK_PERIOD_MS);
        vTaskDelay(ticks > 0U ? ticks : 1U);
    }

    // ---------------------------------------------------------------------------
    // Mutex
    // ---------------------------------------------------------------------------

    // Uses static or dynamic allocation depending on OSAL_FREERTOS_DYNAMIC_ALLOC.
    microsal::result osal_mutex_create(microsal::active_traits::mutex_handle_t* handle, bool recursive) noexcept
    {
        assert(handle != nullptr);
#if defined(OSAL_FREERTOS_DYNAMIC_ALLOC)
        auto* ctx = new (std::nothrow) fr_mutex_ctx{};
#else
        auto* ctx = fr_pool_acquire(fr_mutex_pool, fr_mutex_used);
#endif
        if (ctx == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }
        ctx->recursive = recursive;
#if defined(OSAL_FREERTOS_DYNAMIC_ALLOC)
        ctx->sem = recursive ? xSemaphoreCreateRecursiveMutex() : xSemaphoreCreateMutex();
#else
        ctx->sem = recursive ? xSemaphoreCreateRecursiveMutexStatic(&ctx->storage)
                             : xSemaphoreCreateMutexStatic(&ctx->storage);
#endif
        if (ctx->sem == nullptr)
        {
#if defined(OSAL_FREERTOS_DYNAMIC_ALLOC)
            delete ctx;
#else
            fr_pool_release(fr_mutex_pool, fr_mutex_used, ctx);
#endif
            return microsal::error_code::out_of_resources;
        }
        handle->native = static_cast<void*>(ctx);
        return microsal::ok();
    }

    microsal::result osal_mutex_destroy(microsal::active_traits::mutex_handle_t* handle) noexcept
    {
        if (handle != nullptr && handle->native != nullptr)
        {
            auto* ctx = static_cast<fr_mutex_ctx*>(handle->native);
            vSemaphoreDelete(ctx->sem);
#if !defined(OSAL_FREERTOS_DYNAMIC_ALLOC)
            fr_pool_release(fr_mutex_pool, fr_mutex_used, ctx);
#else
            delete ctx;
#endif
            handle->native = nullptr;
        }
        return microsal::ok();
    }

    microsal::result osal_mutex_lock(microsal::active_traits::mutex_handle_t* handle,
                                     microsal::tick_t                         timeout_ticks) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        const auto*      ctx = static_cast<fr_mutex_ctx*>(handle->native);
        const BaseType_t rc  = ctx->recursive ? xSemaphoreTakeRecursive(ctx->sem, to_freertos_ticks(timeout_ticks))
                                              : xSemaphoreTake(ctx->sem, to_freertos_ticks(timeout_ticks));
        return wait_result(rc, timeout_ticks);
    }

    microsal::result osal_mutex_try_lock(microsal::active_traits::mutex_handle_t* handle) noexcept
    {
        return osal_mutex_lock(handle, microsal::NO_WAIT);
    }

    microsal::result osal_mutex_unlock(microsal::active_traits::mutex_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        const auto*      ctx = static_cast<fr_mutex_ctx*>(handle->native);
        const BaseType_t rc  = ctx->recursive ? xSemaphoreGiveRecursive(ctx->sem) : xSemaphoreGive(ctx->sem);
        return rc == pdTRUE ? microsal::ok() : microsal::error_code::unknown;
    }

    // ---------------------------------------------------------------------------
    // Semaphore
    // ---------------------------------------------------------------------------

    // A max_count of 1 creates a binary semaphore; greater values create a counting
    // semaphore with the specified ceiling.  Uses static or dynamic allocation according
    // to OSAL_FREERTOS_DYNAMIC_ALLOC.
    microsal::result osal_semaphore_create(microsal::active_traits::semaphore_handle_t* handle, unsigned initial_count,
                                           unsigned max_count) noexcept
    {
        assert(handle != nullptr);
        if (max_count == 0U || initial_count > max_count)
        {
            return microsal::error_code::invalid_argument;
        }
        SemaphoreHandle_t sem = nullptr;
#if defined(OSAL_FREERTOS_DYNAMIC_ALLOC)
        if (max_count == 1U)
        {
            sem = xSemaphoreCreateBinary();
            if (sem != nullptr && initial_count > 0U)
            {
                xSemaphoreGive(sem);
            }
        }
        else
        {
            sem =
                xSemaphoreCreateCounting(static_cast<UBaseType_t>(max_count), static_cast<UBaseType_t>(initial_count));
        }
#else
        auto* stor = fr_pool_acquire(fr_sem_pool, fr_sem_used);
        if (stor == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }
        if (max_count == 1U)
        {
            sem = xSemaphoreCreateBinaryStatic(stor);
            if (sem != nullptr && initial_count > 0U)
            {
                xSemaphoreGive(sem);
            }
        }
        else
        {
            sem = xSemaphoreCreateCountingStatic(static_cast<UBaseType_t>(max_count),
                                                 static_cast<UBaseType_t>(initial_count), stor);
        }
#endif
        if (sem == nullptr)
        {
#if !defined(OSAL_FREERTOS_DYNAMIC_ALLOC)
            fr_pool_release(fr_sem_pool, fr_sem_used, stor);
#endif
            return microsal::error_code::out_of_resources;
        }
        handle->native = static_cast<void*>(sem);
        return microsal::ok();
    }

    microsal::result osal_semaphore_destroy(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        if (handle != nullptr && handle->native != nullptr)
        {
            vSemaphoreDelete(static_cast<SemaphoreHandle_t>(handle->native));
#if !defined(OSAL_FREERTOS_DYNAMIC_ALLOC)
            fr_pool_release(fr_sem_pool, fr_sem_used, reinterpret_cast<StaticSemaphore_t*>(handle->native));
#endif
            handle->native = nullptr;
        }
        return microsal::ok();
    }

    microsal::result osal_semaphore_give(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        const BaseType_t rc = xSemaphoreGive(static_cast<SemaphoreHandle_t>(handle->native));
        return (rc == pdTRUE) ? microsal::ok() : microsal::error_code::overflow;
    }

    // Calls xSemaphoreGiveFromISR and invokes portYIELD_FROM_ISR if a
    // higher-priority task was unblocked.
    microsal::result osal_semaphore_give_isr(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        BaseType_t       higher_prio_woken = pdFALSE;
        const BaseType_t rc = xSemaphoreGiveFromISR(static_cast<SemaphoreHandle_t>(handle->native), &higher_prio_woken);
        portYIELD_FROM_ISR(higher_prio_woken);
        return (rc == pdTRUE) ? microsal::ok() : microsal::error_code::overflow;
    }

    microsal::result osal_semaphore_take(microsal::active_traits::semaphore_handle_t* handle,
                                         microsal::tick_t                             timeout_ticks) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        const BaseType_t rc =
            xSemaphoreTake(static_cast<SemaphoreHandle_t>(handle->native), to_freertos_ticks(timeout_ticks));
        return wait_result(rc, timeout_ticks);
    }

    microsal::result osal_semaphore_try_take(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        return osal_semaphore_take(handle, microsal::NO_WAIT);
    }

    // ---------------------------------------------------------------------------
    // Queue
    // ---------------------------------------------------------------------------

    // On the static-alloc path the backend obtains a StaticQueue_t
    // from its fixed control-block pool. buffer always contains
    // exactly capacity * item_size bytes of queue payload data.
    microsal::result osal_queue_create(microsal::active_traits::queue_handle_t* handle, void* buffer,
                                       std::size_t item_size, std::size_t capacity) noexcept
    {
        assert(handle != nullptr);
        assert(buffer != nullptr);
#if defined(OSAL_FREERTOS_DYNAMIC_ALLOC)
        (void)buffer;
        QueueHandle_t q = xQueueCreate(static_cast<UBaseType_t>(capacity), static_cast<UBaseType_t>(item_size));
#else
        auto* sq = fr_pool_acquire(fr_queue_pool, fr_queue_used);
        if (sq == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }
        QueueHandle_t q = xQueueCreateStatic(static_cast<UBaseType_t>(capacity), static_cast<UBaseType_t>(item_size),
                                             static_cast<std::uint8_t*>(buffer), sq);
#endif
        if (q == nullptr)
        {
#if !defined(OSAL_FREERTOS_DYNAMIC_ALLOC)
            fr_pool_release(fr_queue_pool, fr_queue_used, sq);
#endif
            return microsal::error_code::out_of_resources;
        }
        handle->native = static_cast<void*>(q);
        return microsal::ok();
    }

    microsal::result osal_queue_destroy(microsal::active_traits::queue_handle_t* handle) noexcept
    {
        if (handle != nullptr && handle->native != nullptr)
        {
            const auto queue = static_cast<QueueHandle_t>(handle->native);
#if !defined(OSAL_FREERTOS_DYNAMIC_ALLOC)
            auto* const static_queue = reinterpret_cast<StaticQueue_t*>(handle->native);
#endif
            vQueueDelete(queue);
#if !defined(OSAL_FREERTOS_DYNAMIC_ALLOC)
            fr_pool_release(fr_queue_pool, fr_queue_used, static_queue);
#endif
            handle->native = nullptr;
        }
        return microsal::ok();
    }

    microsal::result osal_queue_send(microsal::active_traits::queue_handle_t* handle, const void* item,
                                     microsal::tick_t timeout_ticks) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        const BaseType_t rc =
            xQueueSend(static_cast<QueueHandle_t>(handle->native), item, to_freertos_ticks(timeout_ticks));
        return wait_result(rc, timeout_ticks);
    }

    // Calls xQueueSendFromISR and yields if a higher-priority task was unblocked.
    microsal::result osal_queue_send_isr(microsal::active_traits::queue_handle_t* handle, const void* item) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        BaseType_t       higher_prio_woken = pdFALSE;
        const BaseType_t rc = xQueueSendFromISR(static_cast<QueueHandle_t>(handle->native), item, &higher_prio_woken);
        portYIELD_FROM_ISR(higher_prio_woken);
        return (rc == pdTRUE) ? microsal::ok() : microsal::error_code::overflow;
    }

    microsal::result osal_queue_receive(microsal::active_traits::queue_handle_t* handle, void* item,
                                        microsal::tick_t timeout_ticks) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        const BaseType_t rc =
            xQueueReceive(static_cast<QueueHandle_t>(handle->native), item, to_freertos_ticks(timeout_ticks));
        return wait_result(rc, timeout_ticks);
    }

    // Calls xQueueReceiveFromISR and yields if a higher-priority task was unblocked.
    microsal::result osal_queue_receive_isr(microsal::active_traits::queue_handle_t* handle, void* item) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        BaseType_t       higher_prio_woken = pdFALSE;
        const BaseType_t rc =
            xQueueReceiveFromISR(static_cast<QueueHandle_t>(handle->native), item, &higher_prio_woken);
        portYIELD_FROM_ISR(higher_prio_woken);
        return (rc == pdTRUE) ? microsal::ok() : microsal::error_code::underflow;
    }

    microsal::result osal_queue_peek(microsal::active_traits::queue_handle_t* handle, void* item,
                                     microsal::tick_t timeout_ticks) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        const BaseType_t rc =
            xQueuePeek(static_cast<QueueHandle_t>(handle->native), item, to_freertos_ticks(timeout_ticks));
        return (rc == pdTRUE) ? microsal::ok() : microsal::error_code::would_block;
    }

    std::size_t osal_queue_count(const microsal::active_traits::queue_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return 0U;
        }
        return static_cast<std::size_t>(uxQueueMessagesWaiting(static_cast<QueueHandle_t>(handle->native)));
    }

    std::size_t osal_queue_free(const microsal::active_traits::queue_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return 0U;
        }
        return static_cast<std::size_t>(uxQueueSpacesAvailable(static_cast<QueueHandle_t>(handle->native)));
    }

    // ---------------------------------------------------------------------------
    // Timer
    // ---------------------------------------------------------------------------

    // A small static callback-pair pool (OSAL_FREERTOS_MAX_TIMERS slots) is used to
    // bind the OSAL (callback, arg) pair to the FreeRTOS TimerHandle_t.
    // Uses static or dynamic timer allocation depending on OSAL_FREERTOS_DYNAMIC_ALLOC.
    microsal::result osal_timer_create(microsal::active_traits::timer_handle_t* handle, const char* name,
                                       osal_timer_callback_t callback, void* arg, microsal::tick_t period_ticks,
                                       bool auto_reload) noexcept
    {
        assert(handle != nullptr);
        assert(callback != nullptr);
        assert(period_ticks > 0U);

        fr_cb_pair* p = nullptr;
        taskENTER_CRITICAL();
        for (auto& slot : fr_cb_pairs)
        {
            if (!slot.used)
            {
                p         = &slot;
                slot.used = true;
                break;
            }
        }
        taskEXIT_CRITICAL();
        if (p == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }
        p->fn = callback;
        p->a  = arg;
        p->suppress.store(false, std::memory_order_release);

        auto fr_callback = [](TimerHandle_t th)
        {
            const auto* pair = static_cast<fr_cb_pair*>(pvTimerGetTimerID(th));
            if (pair != nullptr && pair->fn != nullptr && !pair->suppress.load(std::memory_order_acquire))
            {
                pair->fn(pair->a);
            }
        };

#if defined(OSAL_FREERTOS_DYNAMIC_ALLOC)
        TimerHandle_t t = xTimerCreate((name != nullptr) ? name : "osal", static_cast<TickType_t>(period_ticks),
                                       auto_reload ? pdTRUE : pdFALSE, static_cast<void*>(p), fr_callback);
#else
        auto* stor = fr_pool_acquire(fr_timer_pool, fr_timer_used);
        if (stor == nullptr)
        {
            taskENTER_CRITICAL();
            p->used = false;
            taskEXIT_CRITICAL();
            return microsal::error_code::out_of_resources;
        }
        TimerHandle_t t = xTimerCreateStatic((name != nullptr) ? name : "osal", static_cast<TickType_t>(period_ticks),
                                             auto_reload ? pdTRUE : pdFALSE, static_cast<void*>(p), fr_callback, stor);
#endif
        if (t == nullptr)
        {
#if !defined(OSAL_FREERTOS_DYNAMIC_ALLOC)
            fr_pool_release(fr_timer_pool, fr_timer_used, stor);
#endif
            taskENTER_CRITICAL();
            p->used = false;
            taskEXIT_CRITICAL();
            return microsal::error_code::out_of_resources;
        }
        handle->native = static_cast<void*>(t);
        return microsal::ok();
    }

    // Waits for a daemon-queue fence after deletion before reclaiming storage.
    // Must be called from a task with the scheduler running, not a timer callback.
    microsal::result osal_timer_destroy(microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle != nullptr && handle->native != nullptr)
        {
            auto* th = static_cast<TimerHandle_t>(handle->native);
            if (xTaskGetSchedulerState() != taskSCHEDULER_RUNNING ||
                xTaskGetCurrentTaskHandle() == xTimerGetTimerDaemonTaskHandle())
            {
                return microsal::error_code::not_supported;
            }
            auto* pair = static_cast<fr_cb_pair*>(pvTimerGetTimerID(th));
#if defined(OSAL_FREERTOS_DYNAMIC_ALLOC)
            SemaphoreHandle_t done = xSemaphoreCreateBinary();
#else
            StaticSemaphore_t done_storage{};
            SemaphoreHandle_t done = xSemaphoreCreateBinaryStatic(&done_storage);
#endif
            if (done == nullptr)
            {
                return microsal::error_code::out_of_resources;
            }
            if (xTimerDelete(th, portMAX_DELAY) != pdPASS)
            {
                vSemaphoreDelete(done);
                return microsal::error_code::unknown;
            }
            // Commands are FIFO: the fence cannot execute until native deletion completes.
            // portMAX_DELAY is finite when INCLUDE_vTaskSuspend is disabled. Once delete
            // is accepted, retain ownership until the fence has actually completed.
            fr_timer_fence(done);
            vSemaphoreDelete(done);
#if !defined(OSAL_FREERTOS_DYNAMIC_ALLOC)
            fr_pool_release(fr_timer_pool, fr_timer_used, reinterpret_cast<StaticTimer_t*>(handle->native));
#endif
            taskENTER_CRITICAL();
            if (pair != nullptr)
            {
                pair->fn   = nullptr;
                pair->a    = nullptr;
                pair->used = false;
            }
            taskEXIT_CRITICAL();
            handle->native = nullptr;
        }
        return microsal::ok();
    }

    microsal::result osal_timer_start(microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        const BaseType_t rc = xTimerStart(static_cast<TimerHandle_t>(handle->native), 0U);
        return (rc == pdPASS) ? microsal::ok() : microsal::error_code::unknown;
    }

    microsal::result osal_timer_stop(microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        const BaseType_t rc = xTimerStop(static_cast<TimerHandle_t>(handle->native), 0U);
        return rc == pdPASS ? microsal::ok() : microsal::error_code::unknown;
    }

    microsal::result osal_timer_reset(microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        const BaseType_t rc = xTimerReset(static_cast<TimerHandle_t>(handle->native), 0U);
        return (rc == pdPASS) ? microsal::ok() : microsal::error_code::unknown;
    }

    // Settles earlier commands and preserves inactive state and native reload mode.
    // Requires a running scheduler and a non-daemon task.
    microsal::result osal_timer_set_period(microsal::active_traits::timer_handle_t* handle,
                                           microsal::tick_t                         new_period_ticks) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        if (new_period_ticks == 0U || static_cast<TickType_t>(new_period_ticks) == 0U)
        {
            return microsal::error_code::invalid_argument;
        }
        if (xTaskGetSchedulerState() != taskSCHEDULER_RUNNING ||
            xTaskGetCurrentTaskHandle() == xTimerGetTimerDaemonTaskHandle())
        {
            return microsal::error_code::not_supported;
        }
#if defined(OSAL_FREERTOS_DYNAMIC_ALLOC)
        SemaphoreHandle_t done = xSemaphoreCreateBinary();
#else
        StaticSemaphore_t done_storage{};
        SemaphoreHandle_t done = xSemaphoreCreateBinaryStatic(&done_storage);
#endif
        if (done == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }
        auto* const timer = static_cast<TimerHandle_t>(handle->native);
        fr_timer_fence(done);
        const bool active = xTimerIsTimerActive(timer) != pdFALSE;
        auto*      pair   = static_cast<fr_cb_pair*>(pvTimerGetTimerID(timer));
        if (!active)
        {
            // ChangePeriod starts inactive native timers. Suppress expiry throughout
            // the change/stop command window, even when the daemon preempts us.
            pair->suppress.store(true, std::memory_order_release);
        }
        const BaseType_t rc = xTimerChangePeriod(timer, static_cast<TickType_t>(new_period_ticks), portMAX_DELAY);
        if (rc == pdPASS)
        {
            if (!active)
            {
                while (xTimerStop(timer, portMAX_DELAY) != pdPASS)
                {
                }
            }
            fr_timer_fence(done);
        }
        pair->suppress.store(false, std::memory_order_release);
        vSemaphoreDelete(done);
        return rc == pdPASS ? microsal::ok() : microsal::error_code::unknown;
    }

    bool osal_timer_is_active(const microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return false;
        }
        return xTimerIsTimerActive(static_cast<TimerHandle_t>(handle->native)) != pdFALSE;
    }

    // ---------------------------------------------------------------------------
    // Event flags (EventGroup)
    // ---------------------------------------------------------------------------

    // Uses static or dynamic allocation depending on OSAL_FREERTOS_DYNAMIC_ALLOC.
    microsal::result osal_event_flags_create(microsal::active_traits::event_flags_handle_t* handle) noexcept
    {
        assert(handle != nullptr);
#if defined(OSAL_FREERTOS_DYNAMIC_ALLOC)
        EventGroupHandle_t eg = xEventGroupCreate();
#else
        auto* stor = fr_pool_acquire(fr_event_pool, fr_event_used);
        if (stor == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }
        EventGroupHandle_t eg = xEventGroupCreateStatic(stor);
#endif
        if (eg == nullptr)
        {
#if !defined(OSAL_FREERTOS_DYNAMIC_ALLOC)
            fr_pool_release(fr_event_pool, fr_event_used, stor);
#endif
            return microsal::error_code::out_of_resources;
        }
        handle->native = static_cast<void*>(eg);
        return microsal::ok();
    }

    microsal::result osal_event_flags_destroy(microsal::active_traits::event_flags_handle_t* handle) noexcept
    {
        if (handle != nullptr && handle->native != nullptr)
        {
            vEventGroupDelete(static_cast<EventGroupHandle_t>(handle->native));
#if !defined(OSAL_FREERTOS_DYNAMIC_ALLOC)
            fr_pool_release(fr_event_pool, fr_event_used, reinterpret_cast<StaticEventGroup_t*>(handle->native));
#endif
            handle->native = nullptr;
        }
        return microsal::ok();
    }

    microsal::result osal_event_flags_set(microsal::active_traits::event_flags_handle_t* handle,
                                          microsal::event_bits_t                         bits) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        if ((bits & ~microsal::EVENT_BITS_MASK) != 0U)
        {
            return microsal::error_code::invalid_argument;
        }
        xEventGroupSetBits(static_cast<EventGroupHandle_t>(handle->native), static_cast<EventBits_t>(bits));
        return microsal::ok();
    }

    microsal::result osal_event_flags_clear(microsal::active_traits::event_flags_handle_t* handle,
                                            microsal::event_bits_t                         bits) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        if ((bits & ~microsal::EVENT_BITS_MASK) != 0U)
        {
            return microsal::error_code::invalid_argument;
        }
        xEventGroupClearBits(static_cast<EventGroupHandle_t>(handle->native), static_cast<EventBits_t>(bits));
        return microsal::ok();
    }

    microsal::event_bits_t osal_event_flags_get(const microsal::active_traits::event_flags_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return 0U;
        }
        return static_cast<microsal::event_bits_t>(xEventGroupGetBits(static_cast<EventGroupHandle_t>(handle->native)));
    }

}  // extern "C"

namespace
{
microsal::result fr_event_wait(microsal::active_traits::event_flags_handle_t* handle, microsal::event_bits_t wait_bits,
                               microsal::event_bits_t* actual_bits, bool clear_on_exit, microsal::tick_t timeout_ticks,
                               bool all) noexcept
{
    if (actual_bits != nullptr)
    {
        *actual_bits = 0U;
    }
    if (handle == nullptr || handle->native == nullptr)
    {
        return microsal::error_code::not_initialized;
    }
    if (wait_bits == 0U || (wait_bits & ~microsal::EVENT_BITS_MASK) != 0U)
    {
        return microsal::error_code::invalid_argument;
    }
    const auto got =
        xEventGroupWaitBits(static_cast<EventGroupHandle_t>(handle->native), static_cast<EventBits_t>(wait_bits),
                            clear_on_exit ? pdTRUE : pdFALSE, all ? pdTRUE : pdFALSE, to_freertos_ticks(timeout_ticks));

    const auto matched = static_cast<microsal::event_bits_t>(got) & wait_bits;
    const bool ready   = all ? matched == wait_bits : matched != 0U;
    if (!ready)
    {
        return timeout_ticks == microsal::NO_WAIT ? microsal::error_code::would_block : microsal::error_code::timeout;
    }
    if (actual_bits != nullptr)
    {
        *actual_bits = matched;
    }
    return microsal::ok();
}
}  // namespace

extern "C"
{
    microsal::result osal_event_flags_wait_any(microsal::active_traits::event_flags_handle_t* handle,
                                               microsal::event_bits_t wait_bits, microsal::event_bits_t* actual_bits,
                                               bool clear_on_exit, microsal::tick_t timeout_ticks) noexcept
    {
        return fr_event_wait(handle, wait_bits, actual_bits, clear_on_exit, timeout_ticks, false);
    }

    microsal::result osal_event_flags_wait_all(microsal::active_traits::event_flags_handle_t* handle,
                                               microsal::event_bits_t wait_bits, microsal::event_bits_t* actual_bits,
                                               bool clear_on_exit, microsal::tick_t timeout_ticks) noexcept
    {
        return fr_event_wait(handle, wait_bits, actual_bits, clear_on_exit, timeout_ticks, true);
    }

    // Calls xEventGroupSetBitsFromISR and yields if a higher-priority task was unblocked.
    microsal::result osal_event_flags_set_isr(microsal::active_traits::event_flags_handle_t* handle,
                                              microsal::event_bits_t                         bits) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        if ((bits & ~microsal::EVENT_BITS_MASK) != 0U)
        {
            return microsal::error_code::invalid_argument;
        }
        BaseType_t higher_prio_woken = pdFALSE;
        if (xEventGroupSetBitsFromISR(static_cast<EventGroupHandle_t>(handle->native), static_cast<EventBits_t>(bits),
                                      &higher_prio_woken) != pdPASS)
        {
            return microsal::error_code::out_of_resources;
        }
        portYIELD_FROM_ISR(higher_prio_woken);
        return microsal::ok();
    }

    // ---------------------------------------------------------------------------
    // Wait-set — not natively supported on FreeRTOS
    // ---------------------------------------------------------------------------

    microsal::result osal_wait_set_create(microsal::active_traits::wait_set_handle_t* /* handle */) noexcept
    {
        return microsal::error_code::not_supported;
    }
    microsal::result osal_wait_set_destroy(microsal::active_traits::wait_set_handle_t* /* handle */) noexcept
    {
        return microsal::error_code::not_supported;
    }
    microsal::result osal_wait_set_add(microsal::active_traits::wait_set_handle_t* /* h */, int /* fd */,
                                       std::uint32_t /* ev */) noexcept
    {
        return microsal::error_code::not_supported;
    }
    microsal::result osal_wait_set_remove(microsal::active_traits::wait_set_handle_t* /* h */, int /* fd */) noexcept
    {
        return microsal::error_code::not_supported;
    }
    microsal::result osal_wait_set_wait(microsal::active_traits::wait_set_handle_t* /* h */, int* /* ids */,
                                        std::size_t /* max */, std::size_t* n, microsal::tick_t /* timeout */) noexcept
    {
        if (n != nullptr)
        {
            *n = 0U;
        }
        return microsal::error_code::not_supported;
    }

    // ---------------------------------------------------------------------------
    // Condition variable (emulated — Birrell pattern: mutex + semaphore)
    // ---------------------------------------------------------------------------

#include "../common/emulated_condvar.inl"

    // ---------------------------------------------------------------------------
    // Work queue (emulated — OSAL thread + mutex + semaphore + ring buffer)
    // ---------------------------------------------------------------------------

#include "../common/emulated_work_queue.inl"

    // ---------------------------------------------------------------------------
    // Memory pool (emulated — bitmap + mutex + counting semaphore)
    // ---------------------------------------------------------------------------

#include "../common/emulated_memory_pool.inl"

    // ---------------------------------------------------------------------------
    // Read-write lock (emulated — mutex + condvar + counter)
    // ---------------------------------------------------------------------------

#include "../common/emulated_rwlock.inl"

    // ---------------------------------------------------------------------------
    // Native FreeRTOS streams can write a prefix on timeout and read below
    // the trigger level. Use the shared SPSC ring to commit whole writes.
    // ---------------------------------------------------------------------------

#ifndef OSAL_FREERTOS_MAX_STREAM_BUFFERS
#define OSAL_FREERTOS_MAX_STREAM_BUFFERS 8
#endif
#if !defined(OSAL_EMULATED_STREAM_BUFFER_POOL_SIZE)
#define OSAL_EMULATED_STREAM_BUFFER_POOL_SIZE OSAL_FREERTOS_MAX_STREAM_BUFFERS
#endif
#include "../common/emulated_stream_buffer.inl"

    // ---------------------------------------------------------------------------
    // Message buffer (native — xMessageBuffer*)
    // ---------------------------------------------------------------------------

    // Message buffers store variable-length, length-prefixed messages.  On the
    // static-alloc path buffer provides the ring storage and a pool slot provides
    // the control block.  On the dynamic path buffer is ignored.
    microsal::result osal_message_buffer_create(microsal::active_traits::message_buffer_handle_t* handle, void* buffer,
                                                std::size_t capacity) noexcept
    {
        if (handle == nullptr || buffer == nullptr || capacity == 0U)
        {
            return microsal::error_code::invalid_argument;
        }

#if !defined(OSAL_FREERTOS_DYNAMIC_ALLOC)
        StaticStreamBuffer_t* scb = fr_pool_acquire(fr_mbuf_pool, fr_mbuf_used);
        if (scb == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }
        MessageBufferHandle_t h =
            xMessageBufferCreateStatic(static_cast<std::size_t>(capacity), static_cast<std::uint8_t*>(buffer), scb);
        if (h == nullptr)
        {
            fr_pool_release(fr_mbuf_pool, fr_mbuf_used, scb);
            return microsal::error_code::out_of_resources;
        }
#else
        (void)buffer;
        MessageBufferHandle_t h = xMessageBufferCreate(static_cast<std::size_t>(capacity));
        if (h == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }
#endif
        handle->native = h;
        return microsal::ok();
    }

    microsal::result osal_message_buffer_destroy(microsal::active_traits::message_buffer_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto* h = static_cast<MessageBufferHandle_t>(handle->native);
        vMessageBufferDelete(h);
#if !defined(OSAL_FREERTOS_DYNAMIC_ALLOC)
        fr_pool_release(fr_mbuf_pool, fr_mbuf_used, reinterpret_cast<StaticStreamBuffer_t*>(handle->native));
#endif
        handle->native = nullptr;
        return microsal::ok();
    }

    // The entire message (up to len bytes) is written atomically with a length prefix.
    microsal::result osal_message_buffer_send(microsal::active_traits::message_buffer_handle_t* handle, const void* msg,
                                              std::size_t len, microsal::tick_t timeout_ticks) noexcept
    {
        if (handle == nullptr || handle->native == nullptr || msg == nullptr || len == 0U)
        {
            return microsal::error_code::invalid_argument;
        }
        auto*             h    = static_cast<MessageBufferHandle_t>(handle->native);
        const std::size_t sent = xMessageBufferSend(
            h, msg, len, to_freertos_ticks(timeout_ticks));  // NOLINT(cppcoreguidelines-init-variables)
        return (sent == len) ? microsal::ok() : microsal::error_code::timeout;
    }

    // Calls xMessageBufferSendFromISR and yields if a higher-priority task was unblocked.
    microsal::result osal_message_buffer_send_isr(microsal::active_traits::message_buffer_handle_t* handle,
                                                  const void* msg, std::size_t len) noexcept
    {
        if (handle == nullptr || handle->native == nullptr || msg == nullptr || len == 0U)
        {
            return microsal::error_code::invalid_argument;
        }
        BaseType_t        higher_prio_woken = pdFALSE;
        const std::size_t sent =
            xMessageBufferSendFromISR(static_cast<MessageBufferHandle_t>(handle->native), msg, len, &higher_prio_woken);
        portYIELD_FROM_ISR(higher_prio_woken);
        return (sent == len) ? microsal::ok() : microsal::error_code::timeout;
    }

    std::size_t osal_message_buffer_receive(microsal::active_traits::message_buffer_handle_t* handle, void* buf,
                                            std::size_t max_len, microsal::tick_t timeout_ticks) noexcept
    {
        if (handle == nullptr || handle->native == nullptr || buf == nullptr || max_len == 0U)
        {
            return 0U;
        }
        return xMessageBufferReceive(static_cast<MessageBufferHandle_t>(handle->native), buf, max_len,
                                     to_freertos_ticks(timeout_ticks));
    }

    // Calls xMessageBufferReceiveFromISR and yields if a higher-priority task was unblocked.
    std::size_t osal_message_buffer_receive_isr(microsal::active_traits::message_buffer_handle_t* handle, void* buf,
                                                std::size_t max_len) noexcept
    {
        if (handle == nullptr || handle->native == nullptr || buf == nullptr || max_len == 0U)
        {
            return 0U;
        }
        BaseType_t        higher_prio_woken = pdFALSE;
        const std::size_t n = xMessageBufferReceiveFromISR(static_cast<MessageBufferHandle_t>(handle->native), buf,
                                                           max_len, &higher_prio_woken);
        portYIELD_FROM_ISR(higher_prio_woken);
        return n;
    }

    // Uses xStreamBufferNextMessageLengthBytes internally.
    std::size_t osal_message_buffer_available(const microsal::active_traits::message_buffer_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return 0U;
        }
        // xStreamBufferNextMessageLengthBytes returns the exact byte-count of the
        // next queued message (0 if the buffer is empty).
        return xStreamBufferNextMessageLengthBytes(static_cast<StreamBufferHandle_t>(handle->native));
    }

    std::size_t osal_message_buffer_free_space(const microsal::active_traits::message_buffer_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return 0U;
        }
        return xMessageBufferSpacesAvailable(static_cast<MessageBufferHandle_t>(handle->native));
    }

    // Should only be called when no tasks are blocked on the buffer.
    microsal::result osal_message_buffer_reset(microsal::active_traits::message_buffer_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        xMessageBufferReset(static_cast<MessageBufferHandle_t>(handle->native));
        return microsal::ok();
    }

    // ---------------------------------------------------------------------------
    // Spinlock (stub — not natively supported on this backend)
    // ---------------------------------------------------------------------------
#include "../common/emulated_spinlock.inl"

    // ---------------------------------------------------------------------------
    // Barrier (stub — not natively supported on this backend)
    // ---------------------------------------------------------------------------
#include "../common/emulated_barrier.inl"

    // ---------------------------------------------------------------------------
    // Task notification (native — xTaskNotify / xTaskNotifyFromISR / xTaskNotifyWait)
    // ---------------------------------------------------------------------------

    // Uses eSetValueWithOverwrite so the value is always accepted.
    microsal::result osal_task_notify(microsal::active_traits::thread_handle_t* handle, std::uint32_t value) noexcept
    {
        const TaskHandle_t task = fr_task_from_handle(handle);
        if (task == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        xTaskNotify(task, value, eSetValueWithOverwrite);
        return microsal::ok();
    }

    // Yields to a higher-priority task if one was unblocked.
    microsal::result osal_task_notify_isr(microsal::active_traits::thread_handle_t* handle,
                                          std::uint32_t                             value) noexcept
    {
        const TaskHandle_t task = fr_task_from_handle(handle);
        if (task == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        BaseType_t higher_prio_woken = pdFALSE;
        xTaskNotifyFromISR(task, value, eSetValueWithOverwrite, &higher_prio_woken);
        portYIELD_FROM_ISR(higher_prio_woken);
        return microsal::ok();
    }

    microsal::result osal_task_notify_wait(std::uint32_t clear_on_entry, std::uint32_t clear_on_exit,
                                           std::uint32_t* value_out, microsal::tick_t timeout_ticks) noexcept
    {
        const BaseType_t rc =
            xTaskNotifyWait(clear_on_entry, clear_on_exit, value_out, to_freertos_ticks(timeout_ticks));
        return (rc == pdTRUE) ? microsal::ok() : microsal::error_code::timeout;
    }

    std::uintptr_t osal_irq_mask() noexcept
    {
#if defined(OSAL_FREERTOS_IS_IN_ISR)
        configASSERT(!OSAL_FREERTOS_IS_IN_ISR());
#endif
        taskENTER_CRITICAL();
        return 0U;
    }

    void osal_irq_restore(std::uintptr_t state) noexcept
    {
        (void)state;
        taskEXIT_CRITICAL();
    }

}  // extern "C"

// ms_to_ticks is now inline via clock_utils in clock.hpp — no per-class definitions needed.
