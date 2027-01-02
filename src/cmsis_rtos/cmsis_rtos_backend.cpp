// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file cmsis_rtos_backend.cpp
/// @brief CMSIS-RTOS v1 implementation of all OSAL C-linkage functions
/// @details Maps every osal_* function to the CMSIS-RTOS v1 API (cmsis_os.h):
///          - thread    → osThreadCreate / osThreadTerminate
///          - mutex     → osMutexCreate / osMutexWait / osMutexRelease
///          - semaphore → osSemaphoreCreate / osSemaphoreWait / osSemaphoreRelease
///          - queue     → osMessageCreate / osMessagePut / osMessageGet
///          - timer     → osTimerCreate / osTimerStart / osTimerStop
///          - memory_pool → osPoolCreate / osPoolAlloc / osPoolFree
///
///          CMSIS-RTOS v1 does not provide:
///          - Per-object event flags (osSignal is per-thread) → emulated
///          - Condition variable → emulated (Birrell pattern)
///          - Work queue → emulated (thread + ring buffer)
///          - Read-write lock → emulated (mutex + condvar + counter)
///
///          The CMSIS-RTOS v1 API uses definition macros (osMutexDef, etc.) to
///          create static control blocks.  This backend pre-creates pools of
///          definitions for each primitive type.
///
///          Includes required: <cmsis_os.h> (CMSIS-RTOS v1 header)
///          Build macro:       OSAL_BACKEND_CMSIS_RTOS
///
#ifndef OSAL_BACKEND_CMSIS_RTOS
#define OSAL_BACKEND_CMSIS_RTOS
#endif
#include <microsal/microsal.hpp>

#include "../common/tick_extender.hpp"

#include <cmsis_os.h>  ///< CMSIS-RTOS v1 header
#include <atomic>
#include <cassert>
#include <cstring>

// ---------------------------------------------------------------------------
// Pool sizes (tunable)
// ---------------------------------------------------------------------------
#ifndef OSAL_CMSIS1_MAX_THREADS
#define OSAL_CMSIS1_MAX_THREADS 8
#endif
#ifndef OSAL_CMSIS1_MAX_MUTEXES
#define OSAL_CMSIS1_MAX_MUTEXES 16
#endif
#ifndef OSAL_CMSIS1_MAX_SEMS
#define OSAL_CMSIS1_MAX_SEMS 16
#endif
#ifndef OSAL_CMSIS1_MAX_QUEUES
#define OSAL_CMSIS1_MAX_QUEUES 8
#endif
#ifndef OSAL_CMSIS1_MAX_TIMERS
#define OSAL_CMSIS1_MAX_TIMERS 8
#endif
#ifndef OSAL_CMSIS1_MAX_EVENTS
#define OSAL_CMSIS1_MAX_EVENTS 8
#endif
#ifndef OSAL_CMSIS1_MAX_POOLS
#define OSAL_CMSIS1_MAX_POOLS 4
#endif

// ---------------------------------------------------------------------------
// Pool tracking — CMSIS-RTOS v1 IDs are stored directly in handle->native
// ---------------------------------------------------------------------------
namespace
{

struct cmsis1_thread_slot
{
    osThreadId        id{};
    std::atomic<bool> used{};
};
cmsis1_thread_slot cmsis1_threads[OSAL_CMSIS1_MAX_THREADS];

struct cmsis1_mutex_slot
{
    osMutexId         id{};
    std::atomic<bool> used{};
};
cmsis1_mutex_slot cmsis1_mutexes[OSAL_CMSIS1_MAX_MUTEXES];

struct cmsis1_sem_slot
{
    osSemaphoreId         id{};
    std::atomic<bool>     used{};
    std::atomic<unsigned> count{};
    unsigned              maximum{};

    microsal::result reserve() noexcept
    {
        unsigned value = count.load(std::memory_order_relaxed);
        for (unsigned attempt = 0; attempt < 32U; ++attempt)
        {
            if (value >= maximum)
            {
                return microsal::error_code::overflow;
            }
            if (count.compare_exchange_weak(value, value + 1U, std::memory_order_relaxed))
            {
                return microsal::ok();
            }
        }
        return microsal::error_code::would_block;
    }
};
static_assert(std::atomic<unsigned>::is_always_lock_free);
cmsis1_sem_slot cmsis1_sems[OSAL_CMSIS1_MAX_SEMS];

struct cmsis1_queue_slot
{
    osMessageQId             id{};
    std::size_t              item_size{};
    std::size_t              capacity{};
    std::atomic<std::size_t> count{0U};
    std::atomic<bool>        used{};
    std::atomic<bool>        active{};
};
cmsis1_queue_slot cmsis1_queues[OSAL_CMSIS1_MAX_QUEUES];

cmsis1_queue_slot* cmsis1_queue_acquire(std::size_t item_size, std::size_t capacity) noexcept
{
    // CMSIS-RTOS v1 has no portable message-queue delete operation. Reuse a
    // compatible native queue before consuming a previously unused slot.
    for (unsigned pass = 0U; pass < 2U; ++pass)
    {
        for (auto& queue : cmsis1_queues)
        {
            bool inactive = false;
            if (queue.active.compare_exchange_strong(inactive, true, std::memory_order_acquire))
            {
                const bool matches =
                    pass == 0U ? queue.used && queue.item_size == item_size && queue.capacity == capacity : !queue.used;
                if (matches)
                {
                    queue.used      = true;
                    queue.item_size = item_size;
                    queue.capacity  = capacity;
                    queue.count.store(0U, std::memory_order_relaxed);
                    return &queue;
                }
                queue.active.store(false, std::memory_order_release);
            }
        }
    }
    return nullptr;
}

void cmsis1_queue_drain(cmsis1_queue_slot* queue) noexcept
{
    if (queue == nullptr || queue->id == nullptr)
    {
        return;
    }

    while (osMessageGet(queue->id, 0U).status == osEventMessage)
    {
    }
    queue->count.store(0U, std::memory_order_relaxed);
}

struct cmsis1_timer_slot
{
    osTimerId             id{};
    osal_timer_callback_t fn{};
    void*                 arg{};
    microsal::tick_t      period{};
    bool                  auto_reload{};
    std::atomic<bool>     used{};
    std::atomic<bool>     ever_started{};
    std::atomic<bool>     active{};
};
cmsis1_timer_slot cmsis1_timers[OSAL_CMSIS1_MAX_TIMERS];

struct cmsis1_pool_slot
{
    osPoolId          id{};
    std::size_t       block_size{};
    std::size_t       block_count{};
    std::atomic<bool> used{};
};
cmsis1_pool_slot cmsis1_pools[OSAL_CMSIS1_MAX_POOLS];
static_assert(std::atomic<bool>::is_always_lock_free);
static_assert(std::atomic<std::size_t>::is_always_lock_free);

// ---------------------------------------------------------------------------
// Pool helpers
// ---------------------------------------------------------------------------
template<typename T, std::size_t N>
T* slot_acquire(T (&pool)[N]) noexcept
{
    for (std::size_t i = 0; i < N; ++i)
    {
        if (!pool[i].used.exchange(true, std::memory_order_acquire))
        {
            return &pool[i];
        }
    }
    return nullptr;
}

template<typename T, std::size_t N>
void slot_release(T (&pool)[N], T* p) noexcept
{
    (void)pool;
    if (p != nullptr)
    {
        p->used.store(false, std::memory_order_release);
    }
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

constexpr osPriority osal_to_cmsis1_priority(microsal::priority_t p) noexcept
{
    if (p <= 16)
        return osPriorityIdle;
    if (p <= 64)
        return osPriorityLow;
    if (p <= 96)
        return osPriorityBelowNormal;
    if (p <= 160)
        return osPriorityNormal;
    if (p <= 192)
        return osPriorityAboveNormal;
    if (p <= 224)
        return osPriorityHigh;
    return osPriorityRealtime;
}

constexpr uint32_t to_cmsis1_timeout(microsal::tick_t t) noexcept
{
    if (t == microsal::WAIT_FOREVER)
        return osWaitForever;
    return static_cast<uint32_t>(t);
}

// ---------------------------------------------------------------------------
// Timer trampoline
// ---------------------------------------------------------------------------
void cmsis1_timer_callback(void const* arg) noexcept
{
    auto* slot = const_cast<cmsis1_timer_slot*>(static_cast<const cmsis1_timer_slot*>(arg));
    if (slot != nullptr && slot->fn != nullptr)
    {
        if (!slot->auto_reload)
        {
            slot->active.store(false, std::memory_order_release);
        }
        slot->fn(slot->arg);
    }
}

// osKernelSysTick() is 32 bits and may count at the CPU clock (RTX), wrapping after 26.8 s at 160 MHz; see
// tick_extender.hpp for the once-per-half-wrap read requirement.
microsal::detail::tick_extender<std::uint32_t> cmsis_clock;

}  // namespace

extern "C"
{
    // ---------------------------------------------------------------------------
    // Clock
    // ---------------------------------------------------------------------------

    std::int64_t osal_clock_monotonic_ms() noexcept
    {
        const std::uint64_t ticks = cmsis_clock.now([] { return static_cast<std::uint32_t>(osKernelSysTick()); });
        return microsal::detail::ticks_to_ms(ticks, osKernelSysTickFrequency);
    }

    std::int64_t osal_clock_system_ms() noexcept
    {
        return osal_clock_monotonic_ms();
    }

    microsal::tick_t osal_clock_ticks() noexcept
    {
        return static_cast<microsal::tick_t>(osal_clock_monotonic_ms());
    }

    // CMSIS-RTOS v1 timeouts are expressed in milliseconds, so this returns 1000.
    std::uint32_t osal_clock_tick_period_us() noexcept
    {
        return 1000U;  // CMSIS-RTOS v1 timeouts are in ms
    }

    // ---------------------------------------------------------------------------
    // Thread
    // ---------------------------------------------------------------------------

    microsal::result osal_thread_create(microsal::active_traits::thread_handle_t* handle, void (*entry)(void*),
                                        void* arg, microsal::priority_t priority, microsal::affinity_t /*affinity*/,
                                        void* /*stack*/, microsal::stack_size_t stack_bytes,
                                        const char* /*name*/) noexcept
    {
        if (handle == nullptr || entry == nullptr)
        {
            return microsal::error_code::invalid_argument;
        }
        if (handle->native != nullptr)
        {
            return microsal::error_code::already_exists;
        }
        auto* slot = slot_acquire(cmsis1_threads);
        if (slot == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }

        osThreadDef_t def = {};
        def.pthread       = reinterpret_cast<os_pthread>(entry);
        def.tpriority     = osal_to_cmsis1_priority(priority);
        def.stacksize     = static_cast<uint32_t>(stack_bytes);
        def.instances     = 0U;

        slot->id = osThreadCreate(&def, arg);
        if (slot->id == nullptr)
        {
            slot_release(cmsis1_threads, slot);
            return microsal::error_code::out_of_resources;
        }
        handle->native = static_cast<void*>(slot);
        return microsal::ok();
    }

    microsal::result osal_thread_join(microsal::active_traits::thread_handle_t* handle,
                                      microsal::tick_t /*timeout*/) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        return microsal::error_code::not_supported;
    }

    microsal::result osal_thread_detach(microsal::active_traits::thread_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto* slot = static_cast<cmsis1_thread_slot*>(handle->native);
        slot_release(cmsis1_threads, slot);
        handle->native = nullptr;
        return microsal::ok();
    }

    microsal::result osal_thread_set_priority(microsal::active_traits::thread_handle_t* handle,
                                              microsal::priority_t                      priority) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto*          slot = static_cast<cmsis1_thread_slot*>(handle->native);
        const osStatus s    = osThreadSetPriority(slot->id, osal_to_cmsis1_priority(priority));
        return (s == osOK) ? microsal::ok() : microsal::error_code::unknown;
    }

    microsal::result osal_thread_set_affinity(microsal::active_traits::thread_handle_t* /*handle*/,
                                              microsal::affinity_t /*affinity*/) noexcept
    {
        return microsal::error_code::not_supported;
    }

    microsal::result osal_thread_suspend(microsal::active_traits::thread_handle_t* handle) noexcept
    {
        (void)handle;
        return microsal::error_code::not_supported;
    }

    microsal::result osal_thread_resume(microsal::active_traits::thread_handle_t* handle) noexcept
    {
        (void)handle;
        return microsal::error_code::not_supported;
    }

    void osal_thread_yield() noexcept
    {
        osThreadYield();
    }

    void osal_thread_sleep_ms(std::uint32_t ms) noexcept
    {
        osDelay(ms);
    }

    // ---------------------------------------------------------------------------
    // Mutex
    // ---------------------------------------------------------------------------

    microsal::result osal_mutex_create(microsal::active_traits::mutex_handle_t* handle, bool /*recursive*/) noexcept
    {
        assert(handle != nullptr);
        auto* slot = slot_acquire(cmsis1_mutexes);
        if (slot == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }

        osMutexDef_t def = {};
        slot->id         = osMutexCreate(&def);
        if (slot->id == nullptr)
        {
            slot_release(cmsis1_mutexes, slot);
            return microsal::error_code::out_of_resources;
        }
        handle->native = static_cast<void*>(slot);
        return microsal::ok();
    }

    microsal::result osal_mutex_destroy(microsal::active_traits::mutex_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        auto* slot = static_cast<cmsis1_mutex_slot*>(handle->native);
        if (osMutexDelete(slot->id) != osOK)
        {
            return microsal::error_code::unknown;
        }
        slot_release(cmsis1_mutexes, slot);
        handle->native = nullptr;
        return microsal::ok();
    }

    microsal::result osal_mutex_lock(microsal::active_traits::mutex_handle_t* handle,
                                     microsal::tick_t                         timeout_ticks) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto*          slot = static_cast<cmsis1_mutex_slot*>(handle->native);
        const osStatus s    = osMutexWait(slot->id, to_cmsis1_timeout(timeout_ticks));
        if (s == osOK)
        {
            return microsal::ok();
        }
        if (timeout_ticks == microsal::NO_WAIT)
        {
            return microsal::error_code::would_block;
        }
        return microsal::error_code::timeout;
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
        auto*          slot = static_cast<cmsis1_mutex_slot*>(handle->native);
        const osStatus s    = osMutexRelease(slot->id);
        return (s == osOK) ? microsal::ok() : microsal::error_code::unknown;
    }

    // ---------------------------------------------------------------------------
    // Semaphore
    // ---------------------------------------------------------------------------

    microsal::result osal_semaphore_create(microsal::active_traits::semaphore_handle_t* handle, unsigned initial_count,
                                           unsigned max_count) noexcept
    {
        if (handle == nullptr || max_count == 0U || initial_count > max_count ||
            max_count > static_cast<unsigned>(INT32_MAX))
        {
            return microsal::error_code::invalid_argument;
        }
        assert(handle != nullptr);
        auto* slot = slot_acquire(cmsis1_sems);
        if (slot == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }

        osSemaphoreDef_t def = {};
        slot->maximum        = max_count;
        slot->count.store(initial_count, std::memory_order_relaxed);
        slot->id = osSemaphoreCreate(&def, static_cast<int32_t>(initial_count));
        if (slot->id == nullptr)
        {
            slot_release(cmsis1_sems, slot);
            return microsal::error_code::out_of_resources;
        }
        handle->native = static_cast<void*>(slot);
        return microsal::ok();
    }

    microsal::result osal_semaphore_destroy(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        auto* slot = static_cast<cmsis1_sem_slot*>(handle->native);
        if (osSemaphoreDelete(slot->id) != osOK)
        {
            return microsal::error_code::unknown;
        }
        slot_release(cmsis1_sems, slot);
        handle->native = nullptr;
        return microsal::ok();
    }

    microsal::result osal_semaphore_give(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto*      slot     = static_cast<cmsis1_sem_slot*>(handle->native);
        const auto reserved = slot->reserve();
        if (!reserved.ok())
        {
            return reserved;
        }
        const osStatus s = osSemaphoreRelease(slot->id);
        if (s != osOK)
        {
            slot->count.fetch_sub(1U, std::memory_order_relaxed);
        }
        return (s == osOK) ? microsal::ok() : microsal::error_code::unknown;
    }

    microsal::result osal_semaphore_give_isr(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        return osal_semaphore_give(handle);  // CMSIS-RTOS v1 Release is ISR-safe
    }

    microsal::result osal_semaphore_take(microsal::active_traits::semaphore_handle_t* handle,
                                         microsal::tick_t                             timeout_ticks) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto*         slot   = static_cast<cmsis1_sem_slot*>(handle->native);
        const int32_t tokens = osSemaphoreWait(slot->id, to_cmsis1_timeout(timeout_ticks));
        if (tokens > 0)
        {
            slot->count.fetch_sub(1U, std::memory_order_relaxed);
            return microsal::ok();
        }
        return (timeout_ticks == microsal::NO_WAIT) ? microsal::error_code::would_block : microsal::error_code::timeout;
    }

    microsal::result osal_semaphore_try_take(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        return osal_semaphore_take(handle, microsal::NO_WAIT);
    }

    // ---------------------------------------------------------------------------
    // Queue (osMessageQ)
    // ---------------------------------------------------------------------------

    microsal::result osal_queue_create(microsal::active_traits::queue_handle_t* handle, void* /*buffer*/,
                                       std::size_t item_size, std::size_t capacity) noexcept
    {
        if (handle == nullptr || item_size == 0U || capacity == 0U)
        {
            return microsal::error_code::invalid_argument;
        }
#if SIZE_MAX > UINT32_MAX
        if (capacity > UINT32_MAX)
        {
            return microsal::error_code::invalid_argument;
        }
#endif
        if (item_size > sizeof(std::uint32_t))
        {
            return microsal::error_code::not_supported;
        }

        auto* slot = cmsis1_queue_acquire(item_size, capacity);
        if (slot == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }

        if (slot->id != nullptr)
        {
            cmsis1_queue_drain(slot);
            handle->native = static_cast<void*>(slot);
            return microsal::ok();
        }

        osMessageQDef_t def = {};
        def.queue_sz        = static_cast<uint32_t>(capacity);
        def.item_sz         = static_cast<uint32_t>(item_size);

        slot->id = osMessageCreate(&def, nullptr);
        if (slot->id == nullptr)
        {
            slot->item_size = 0U;
            slot->capacity  = 0U;
            slot->used      = false;
            slot->active.store(false, std::memory_order_release);
            return microsal::error_code::out_of_resources;
        }
        handle->native = static_cast<void*>(slot);
        return microsal::ok();
    }

    // CMSIS-RTOS v1 has no portable queue-delete operation. The
    // native queue is drained and retained for compatible reuse.
    microsal::result osal_queue_destroy(microsal::active_traits::queue_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        auto* slot = static_cast<cmsis1_queue_slot*>(handle->native);
        cmsis1_queue_drain(slot);
        slot->active.store(false, std::memory_order_release);
        handle->native = nullptr;
        return microsal::ok();
    }

    microsal::result osal_queue_send(microsal::active_traits::queue_handle_t* handle, const void* item,
                                     microsal::tick_t timeout_ticks) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto* slot = static_cast<cmsis1_queue_slot*>(handle->native);
        if (item == nullptr)
        {
            return microsal::error_code::invalid_argument;
        }
        uint32_t val = 0U;
        std::memcpy(&val, item, slot->item_size);
        const auto start = osKernelSysTick();
        for (;;)
        {
            // Reserve before publication: a woken receiver must see its count.
            std::size_t count = slot->count.load(std::memory_order_relaxed);
            if (count < slot->capacity &&
                slot->count.compare_exchange_strong(count, count + 1U, std::memory_order_relaxed))
            {
                if (osMessagePut(slot->id, val, 0U) == osOK)
                {
                    return microsal::ok();
                }
                slot->count.fetch_sub(1U, std::memory_order_relaxed);
            }
            if (timeout_ticks == microsal::NO_WAIT)
            {
                return microsal::error_code::would_block;
            }
            const auto elapsed = static_cast<std::uint32_t>(osKernelSysTick() - start);
            if (timeout_ticks != microsal::WAIT_FOREVER &&
                static_cast<std::uint64_t>(elapsed) * 1000U / osKernelSysTickFrequency >= timeout_ticks)
            {
                return microsal::error_code::timeout;
            }
            if (osDelay(1U) != osOK)
            {
                return microsal::error_code::unknown;
            }
        }
    }

    microsal::result osal_queue_send_isr(microsal::active_traits::queue_handle_t* handle, const void* item) noexcept
    {
        return osal_queue_send(handle, item, microsal::NO_WAIT);  // ISR-safe in CMSIS-RTOS v1
    }

    microsal::result osal_queue_receive(microsal::active_traits::queue_handle_t* handle, void* item,
                                        microsal::tick_t timeout_ticks) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto* slot = static_cast<cmsis1_queue_slot*>(handle->native);
        if (item == nullptr)
        {
            return microsal::error_code::invalid_argument;
        }
        osEvent ev = osMessageGet(slot->id, to_cmsis1_timeout(timeout_ticks));
        if (ev.status == osEventMessage)
        {
            uint32_t val = ev.value.v;
            std::memcpy(item, &val, slot->item_size);
            slot->count.fetch_sub(1U, std::memory_order_relaxed);
            return microsal::ok();
        }
        return (timeout_ticks == microsal::NO_WAIT) ? microsal::error_code::would_block : microsal::error_code::timeout;
    }

    microsal::result osal_queue_receive_isr(microsal::active_traits::queue_handle_t* handle, void* item) noexcept
    {
        return osal_queue_receive(handle, item, microsal::NO_WAIT);
    }

    microsal::result osal_queue_peek(microsal::active_traits::queue_handle_t* /*handle*/, void* /*item*/,
                                     microsal::tick_t /*timeout*/) noexcept
    {
        return microsal::error_code::not_supported;  // CMSIS-RTOS v1 has no peek
    }

    std::size_t osal_queue_count(const microsal::active_traits::queue_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return 0U;
        }
        const auto* slot = static_cast<const cmsis1_queue_slot*>(handle->native);
        return slot->count.load(std::memory_order_relaxed);
    }

    std::size_t osal_queue_free(const microsal::active_traits::queue_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return 0U;
        }
        const auto* slot  = static_cast<const cmsis1_queue_slot*>(handle->native);
        const auto  count = slot->count.load(std::memory_order_relaxed);
        return (count >= slot->capacity) ? 0U : (slot->capacity - count);
    }

    // ---------------------------------------------------------------------------
    // Timer (osTimer)
    // ---------------------------------------------------------------------------

    microsal::result osal_timer_create(microsal::active_traits::timer_handle_t* handle, const char* /*name*/,
                                       osal_timer_callback_t callback, void* arg, microsal::tick_t period_ticks,
                                       bool auto_reload) noexcept
    {
        if (handle == nullptr || callback == nullptr || period_ticks == 0U || period_ticks == microsal::WAIT_FOREVER ||
            period_ticks > UINT32_MAX)
        {
            return microsal::error_code::invalid_argument;
        }
        if (handle->native != nullptr)
        {
            return microsal::error_code::already_exists;
        }
        auto* slot = slot_acquire(cmsis1_timers);
        if (slot == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }
        slot->fn          = callback;
        slot->arg         = arg;
        slot->period      = period_ticks;
        slot->auto_reload = auto_reload;
        slot->ever_started.store(false, std::memory_order_relaxed);
        slot->active.store(false, std::memory_order_relaxed);

        osTimerDef_t def = {};
        def.ptimer       = cmsis1_timer_callback;

        slot->id = osTimerCreate(&def, auto_reload ? osTimerPeriodic : osTimerOnce, slot);
        if (slot->id == nullptr)
        {
            slot_release(cmsis1_timers, slot);
            return microsal::error_code::out_of_resources;
        }
        handle->native = static_cast<void*>(slot);
        return microsal::ok();
    }

    microsal::result osal_timer_destroy(microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        auto* slot = static_cast<cmsis1_timer_slot*>(handle->native);
        // CMSIS v1 does not specify a queued-callback reclamation barrier.
        if (slot->ever_started.load(std::memory_order_acquire))
        {
            return microsal::error_code::not_supported;
        }
        if (osTimerDelete(slot->id) != osOK)
        {
            return microsal::error_code::unknown;
        }
        slot->fn = nullptr;
        slot_release(cmsis1_timers, slot);
        handle->native = nullptr;
        return microsal::ok();
    }

    microsal::result osal_timer_start(microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto* slot = static_cast<cmsis1_timer_slot*>(handle->native);
        slot->ever_started.store(true, std::memory_order_release);
        slot->active.store(true, std::memory_order_release);
        const osStatus s = osTimerStart(slot->id, static_cast<uint32_t>(slot->period));
        if (s != osOK)
        {
            slot->active.store(false, std::memory_order_release);
        }
        return (s == osOK) ? microsal::ok() : microsal::error_code::unknown;
    }

    microsal::result osal_timer_stop(microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto*          slot = static_cast<cmsis1_timer_slot*>(handle->native);
        const osStatus s    = osTimerStop(slot->id);
        if (s == osOK)
        {
            slot->active.store(false, std::memory_order_release);
        }
        return (s == osOK) ? microsal::ok() : microsal::error_code::unknown;
    }

    microsal::result osal_timer_reset(microsal::active_traits::timer_handle_t* handle) noexcept
    {
        osal_timer_stop(handle);
        return osal_timer_start(handle);
    }

    microsal::result osal_timer_set_period(microsal::active_traits::timer_handle_t* handle,
                                           microsal::tick_t                         new_period_ticks) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto* slot = static_cast<cmsis1_timer_slot*>(handle->native);
        if (new_period_ticks == 0U || new_period_ticks == microsal::WAIT_FOREVER || new_period_ticks > UINT32_MAX)
        {
            return microsal::error_code::invalid_argument;
        }
        if (slot->active.load(std::memory_order_acquire))
        {
            return microsal::error_code::not_supported;
        }
        slot->period = new_period_ticks;
        // Will take effect on next start
        return microsal::ok();
    }

    // CMSIS-RTOS v1 has no osTimerIsRunning; track start/stop and one-shot expiry.
    bool osal_timer_is_active(const microsal::active_traits::timer_handle_t* handle) noexcept
    {
        return handle != nullptr && handle->native != nullptr &&
               static_cast<const cmsis1_timer_slot*>(handle->native)->active.load(std::memory_order_acquire);
    }

    // ---------------------------------------------------------------------------
    // Event flags (emulated — shared OSAL mutex + per-waiter semaphores)
    // ---------------------------------------------------------------------------
#include "../common/emulated_event_flags.inl"

    // ---------------------------------------------------------------------------
    // Wait-set — not supported
    // ---------------------------------------------------------------------------

    microsal::result osal_wait_set_create(microsal::active_traits::wait_set_handle_t*) noexcept
    {
        return microsal::error_code::not_supported;
    }
    microsal::result osal_wait_set_destroy(microsal::active_traits::wait_set_handle_t*) noexcept
    {
        return microsal::error_code::not_supported;
    }
    microsal::result osal_wait_set_add(microsal::active_traits::wait_set_handle_t*, int, std::uint32_t) noexcept
    {
        return microsal::error_code::not_supported;
    }
    microsal::result osal_wait_set_remove(microsal::active_traits::wait_set_handle_t*, int) noexcept
    {
        return microsal::error_code::not_supported;
    }
    microsal::result osal_wait_set_wait(microsal::active_traits::wait_set_handle_t*, int*, std::size_t, std::size_t* n,
                                        microsal::tick_t) noexcept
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

#define OSAL_WQ_NO_JOIN
#include "../common/emulated_work_queue.inl"

    // ---------------------------------------------------------------------------
    // Memory pool (native — osPool API)
    // ---------------------------------------------------------------------------

    microsal::result osal_memory_pool_create(microsal::active_traits::memory_pool_handle_t* handle, void* /*buffer*/,
                                             std::size_t /*buf_bytes*/, std::size_t block_size, std::size_t block_count,
                                             const char* /*name*/) noexcept
    {
        assert(handle != nullptr);
        auto* slot = slot_acquire(cmsis1_pools);
        if (slot == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }
        slot->block_size  = block_size;
        slot->block_count = block_count;

        osPoolDef_t def = {};
        def.pool_sz     = static_cast<uint32_t>(block_count);
        def.item_sz     = static_cast<uint32_t>(block_size);

        slot->id = osPoolCreate(&def);
        if (slot->id == nullptr)
        {
            slot_release(cmsis1_pools, slot);
            return microsal::error_code::out_of_resources;
        }
        handle->native = static_cast<void*>(slot);
        return microsal::ok();
    }

    // CMSIS-RTOS v1 has no osPoolDelete; only the tracking slot is freed.
    microsal::result osal_memory_pool_destroy(microsal::active_traits::memory_pool_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        auto* slot = static_cast<cmsis1_pool_slot*>(handle->native);
        // CMSIS-RTOS v1 has no osPoolDelete; release tracking slot
        slot_release(cmsis1_pools, slot);
        handle->native = nullptr;
        return microsal::ok();
    }

    void* osal_memory_pool_allocate(microsal::active_traits::memory_pool_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return nullptr;
        }
        auto* slot = static_cast<cmsis1_pool_slot*>(handle->native);
        return osPoolAlloc(slot->id);
    }

    // Timeout is ignored; delegates to osal_memory_pool_allocate().
    void* osal_memory_pool_allocate_timed(microsal::active_traits::memory_pool_handle_t* handle,
                                          microsal::tick_t /*timeout*/) noexcept
    {
        // CMSIS-RTOS v1 osPoolAlloc is non-blocking only
        return osal_memory_pool_allocate(handle);
    }

    microsal::result osal_memory_pool_deallocate(microsal::active_traits::memory_pool_handle_t* handle,
                                                 void*                                          block) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto*          slot = static_cast<cmsis1_pool_slot*>(handle->native);
        const osStatus s    = osPoolFree(slot->id, block);
        return (s == osOK) ? microsal::ok() : microsal::error_code::unknown;
    }

    std::size_t osal_memory_pool_available(const microsal::active_traits::memory_pool_handle_t* /*handle*/) noexcept
    {
        // CMSIS-RTOS v1 has no pool count query
        return 0U;
    }

    // ---------------------------------------------------------------------------
    // Read-write lock (emulated — mutex + condvar + counter)
    // ---------------------------------------------------------------------------

#include "../common/emulated_rwlock.inl"

    // ---------------------------------------------------------------------------
    // Stream buffer (emulated — SPSC lock-free ring + binary semaphores)
    // ---------------------------------------------------------------------------

#include "../common/emulated_stream_buffer.inl"

    // ---------------------------------------------------------------------------
    // Message buffer (emulated — length-prefixed SPSC ring + binary semaphores)
    // ---------------------------------------------------------------------------

#include "../common/emulated_message_buffer.inl"
    // ---------------------------------------------------------------------------
    // Spinlock
    // ---------------------------------------------------------------------------
#include "../common/emulated_spinlock.inl"

    // ---------------------------------------------------------------------------
    // Barrier
    // ---------------------------------------------------------------------------
#include "../common/emulated_barrier.inl"

    // ---------------------------------------------------------------------------
    // Task notification
    // ---------------------------------------------------------------------------
#include "../common/emulated_task_notify.inl"

}  // extern "C"
