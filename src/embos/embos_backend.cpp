// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file embos_backend.cpp
/// @brief SEGGER embOS implementation of all OSAL C-linkage functions
/// @details Maps every osal_* function to SEGGER embOS native API:
///          - thread   → OS_TASK_CreateEx / OS_TASK_Terminate
///          - mutex    → OS_MUTEX_Create / OS_MUTEX_LockTimed / OS_MUTEX_Unlock
///          - semaphore→ OS_SEMAPHORE_Create / OS_SEMAPHORE_TakeTimed / OS_SEMAPHORE_Give
///          - queue    → fixed-size values in caller-owned storage
///          - timer    → OS_TIMER_CreateEx / OS_TIMER_Start / OS_TIMER_Stop
///          - event_flags→ OS_EVENT_Set / OS_EVENT_GetMaskTimed / OS_EVENT_Reset
///          - task notify→ per-thread 32-bit word + one reserved OS_TASKEVENT bit
///                         (OSAL_EMBOS_NOTIFY_EVENT) waited with OS_TASKEVENT_GetSingle*
///
///          All kernel objects are held in static pools.
///          Dynamic allocation is never used.
///
///          Includes required: <RTOS.h> (embOS master header)
///          Build macro:       OSAL_BACKEND_EMBOS
///
#ifndef OSAL_BACKEND_EMBOS
#define OSAL_BACKEND_EMBOS
#endif
#include <microsal/microsal.hpp>

#include "../common/priority_mapping.hpp"
#include "../common/tick_extender.hpp"

#include <RTOS.h>  ///< SEGGER embOS header
#include <atomic>
#include <limits>
#include <cassert>
#include <cstring>

// ---------------------------------------------------------------------------
// Pool sizes
// ---------------------------------------------------------------------------
#define OSAL_EMBOS_MAX_THREADS 8
#define OSAL_EMBOS_MAX_MUTEXES 16
#define OSAL_EMBOS_MAX_SEMS 16
#define OSAL_EMBOS_MAX_QUEUES 8
#define OSAL_EMBOS_MAX_TIMERS 8
#define OSAL_EMBOS_MAX_EVENTS 8

// ---------------------------------------------------------------------------
// Static pools
// ---------------------------------------------------------------------------
namespace
{
struct bounded_sem_count
{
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
bounded_sem_count eos_sem_counts[OSAL_EMBOS_MAX_SEMS];

OS_TASK           eos_tasks[OSAL_EMBOS_MAX_THREADS];
std::atomic<bool> eos_task_used[OSAL_EMBOS_MAX_THREADS];

// embOS task routines must not return (OS_ERR_TASK_ENDS_WITHOUT_TERMINATE), and a self-terminated task still uses
// its control block and stack until the next task switch. Entries therefore run in eos_thread_trampoline, which
// signals done and parks; join waits for done, then terminates the parked task before releasing the slot and stack.
struct eos_thread_slot
{
    void (*entry)(void*) = nullptr;
    void*        arg     = nullptr;
    OS_SEMAPHORE done{};
};
eos_thread_slot eos_thread_slots[OSAL_EMBOS_MAX_THREADS];

/// @brief Returns the pool index of @p task, or OSAL_EMBOS_MAX_THREADS for tasks not created by micrOSAL.
std::size_t eos_task_index(const OS_TASK* task) noexcept
{
    const auto base = reinterpret_cast<std::uintptr_t>(&eos_tasks[0]);
    const auto addr = reinterpret_cast<std::uintptr_t>(task);
    if (addr < base || addr >= base + sizeof(eos_tasks) || ((addr - base) % sizeof(OS_TASK)) != 0U)
    {
        return OSAL_EMBOS_MAX_THREADS;
    }
    return (addr - base) / sizeof(OS_TASK);
}

void eos_thread_trampoline(void* context) noexcept
{
    auto* slot = static_cast<eos_thread_slot*>(context);
    slot->entry(slot->arg);
    OS_SEMAPHORE_Give(&slot->done);
    for (;;)
    {
        OS_TASK_Suspend(nullptr);
    }
}

// Task notification: a 32-bit word per pool task plus one reserved task-event bit that marks it pending. The
// default is the top OS_TASKEVENT bit; override it if the application already uses that bit on OSAL threads.
#ifndef OSAL_EMBOS_NOTIFY_EVENT
#define OSAL_EMBOS_NOTIFY_EVENT (static_cast<OS_TASKEVENT>(1U) << ((sizeof(OS_TASKEVENT) * 8U) - 1U))
#endif
constexpr OS_TASKEVENT eos_notify_pending = static_cast<OS_TASKEVENT>(OSAL_EMBOS_NOTIFY_EVENT);
static_assert(eos_notify_pending != 0U && (eos_notify_pending & (eos_notify_pending - 1U)) == 0U,
              "OSAL_EMBOS_NOTIFY_EVENT must be exactly one OS_TASKEVENT bit");
std::atomic<std::uint32_t> eos_notify_word[OSAL_EMBOS_MAX_THREADS];
static_assert(std::atomic<std::uint32_t>::is_always_lock_free);

/// @brief Returns the notification word of a pool task, or nullptr for tasks not created by micrOSAL.
std::atomic<std::uint32_t>* eos_notify_word_of(const OS_TASK* task) noexcept
{
    const std::size_t index = eos_task_index(task);
    return (index < OSAL_EMBOS_MAX_THREADS) ? &eos_notify_word[index] : nullptr;
}

OS_MUTEX          eos_mutexes[OSAL_EMBOS_MAX_MUTEXES];
std::atomic<bool> eos_mutex_used[OSAL_EMBOS_MAX_MUTEXES];
OS_SEMAPHORE      eos_sems[OSAL_EMBOS_MAX_SEMS];
std::atomic<bool> eos_sem_used[OSAL_EMBOS_MAX_SEMS];

struct eos_queue_slot
{
    std::uint8_t*     storage{};
    std::size_t       item_size{}, capacity{}, head{}, tail{}, count{};
    std::atomic<bool> used{false};
};
eos_queue_slot eos_queues[OSAL_EMBOS_MAX_QUEUES];

struct eos_timer_slot
{
    OS_TIMER_EX           tmr{};
    osal_timer_callback_t fn          = nullptr;
    void*                 arg         = nullptr;
    OS_TIME               period      = 0;
    bool                  auto_reload = false;
    std::atomic<bool>     used{false};
    std::atomic<bool>     callback_gate{false};
    std::atomic<bool>     ever_started{false};
    std::atomic<bool>     active{false};
};
eos_timer_slot eos_timers[OSAL_EMBOS_MAX_TIMERS];

// Each blocked wait_all owns a private manual-reset event on its stack.
// The IRQ guard serializes list access with both task and ISR posts.
struct eos_all_waiter
{
    OS_TASKEVENT    mask;
    eos_all_waiter* next{};
    OS_EVENT        ready{};
};
eos_all_waiter*   eos_waiters[OSAL_EMBOS_MAX_EVENTS]{};
OS_EVENT          eos_events[OSAL_EMBOS_MAX_EVENTS];
std::atomic<bool> eos_event_used[OSAL_EMBOS_MAX_EVENTS];
static_assert(std::atomic<bool>::is_always_lock_free);

struct eos_irq_guard
{
    eos_irq_guard() { OS_IncDI(); }
    ~eos_irq_guard() { OS_DecRI(); }
};

// ---------------------------------------------------------------------------
// Pool helpers
// ---------------------------------------------------------------------------
template<typename T, std::size_t N>
T* pool_acquire(T (&pool)[N], std::atomic<bool> (&used)[N]) noexcept
{
    for (std::size_t i = 0; i < N; ++i)
    {
        if (!used[i].exchange(true, std::memory_order_acquire))
        {
            return &pool[i];
        }
    }
    return nullptr;
}

template<typename T, std::size_t N>
void pool_release(T (&pool)[N], std::atomic<bool> (&used)[N], T* p) noexcept
{
    for (std::size_t i = 0; i < N; ++i)
    {
        if (&pool[i] == p)
        {
            used[i].store(false, std::memory_order_release);
            return;
        }
    }
}

template<typename T, std::size_t N>
T* pool_acquire_by_used(T (&pool)[N]) noexcept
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
void pool_release_by_used(T (&pool)[N], T* p) noexcept
{
    for (std::size_t i = 0; i < N; ++i)
    {
        if (&pool[i] == p)
        {
            pool[i].used.store(false, std::memory_order_release);
            return;
        }
    }
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

constexpr OS_PRIO osal_to_embos_priority(microsal::priority_t p) noexcept
{
    p = microsal::detail::clamp_osal_priority(p);
    if (p == 0)
    {
        return 1U;  // minimum non-idle
    }
    return static_cast<OS_PRIO>(p);
}

// embOS timed APIs accept 1..max(OS_TIME); larger values would wrap negative.
constexpr OS_TIME embos_max_timeout = std::numeric_limits<OS_TIME>::max();

// ---------------------------------------------------------------------------
// Timer callback
// ---------------------------------------------------------------------------
void eos_timer_callback(void* p_arg) noexcept
{
    auto* slot = static_cast<eos_timer_slot*>(p_arg);
    if (slot == nullptr || slot->callback_gate.exchange(true, std::memory_order_acquire))
    {
        return;
    }
    if (slot->active && slot->fn != nullptr)
    {
        slot->active = slot->auto_reload;
        slot->fn(slot->arg);
    }
    // Retain the lifetime gate through rearm: callback-side destroy must fail.
    if (slot->active && slot->auto_reload)
    {
        OS_TIMER_StartEx(&slot->tmr);
    }
    slot->callback_gate.store(false, std::memory_order_release);
}

// OS_TIME_GetTicks32() wraps (about 49.7 days at 1 kHz); see tick_extender.hpp for the once-per-half-wrap read
// requirement. Only osal_clock_ticks() depends on it, and only when microsal::tick_t is wider than 32 bits.
microsal::detail::tick_extender<std::uint32_t> embos_tick_clock;

std::uint32_t embos_ticks32() noexcept
{
    return static_cast<std::uint32_t>(OS_TIME_GetTicks32());
}

class embos_timeout
{
public:
    explicit embos_timeout(microsal::tick_t ticks) noexcept : remaining_{ticks}, last_{embos_ticks32()} {}

    bool expired() noexcept
    {
        const std::uint32_t now     = embos_ticks32();
        const std::uint32_t elapsed = now - last_;
        last_                       = now;
        remaining_ -= (elapsed < remaining_) ? elapsed : remaining_;
        return remaining_ == 0U;
    }

    OS_TIME chunk() const noexcept
    {
        return remaining_ > static_cast<std::uint64_t>(embos_max_timeout) ? embos_max_timeout
                                                                          : static_cast<OS_TIME>(remaining_);
    }

private:
    std::uint64_t remaining_;
    std::uint32_t last_;
};

// Native timeout expiry ends a chunk, not necessarily the full OSAL wait.
template<typename Wait>
bool embos_timed_wait(microsal::tick_t ticks, Wait wait) noexcept
{
    embos_timeout timeout{ticks};
    do
    {
        if (wait(timeout.chunk()) != 0)
        {
            return true;
        }
    } while (!timeout.expired());
    return false;
}

}  // namespace

extern "C"
{
    // ---------------------------------------------------------------------------
    // Clock
    // ---------------------------------------------------------------------------

    // OS_TIME_Get_us64() is embOS's 64-bit timestamp since reset, so this clock has no read requirement.
    std::int64_t osal_clock_monotonic_ms() noexcept
    {
        return static_cast<std::int64_t>(OS_TIME_Get_us64() / 1000U);
    }

    std::int64_t osal_clock_system_ms() noexcept
    {
        return osal_clock_monotonic_ms();
    }

    microsal::tick_t osal_clock_ticks() noexcept
    {
        return static_cast<microsal::tick_t>(embos_tick_clock.now(embos_ticks32));
    }

    // Milliseconds per 1000 ticks is microseconds per tick; embOS requires a 1:1 tick-to-interrupt ratio here.
    std::uint32_t osal_clock_tick_period_us() noexcept
    {
        const OS_U64 period_us = OS_TIME_ConvertTicks2ms(1000U);
        return (period_us > 0U) ? static_cast<std::uint32_t>(period_us) : 1U;
    }

    // ---------------------------------------------------------------------------
    // Thread (Task)
    // ---------------------------------------------------------------------------

    microsal::result osal_thread_create(microsal::active_traits::thread_handle_t* handle, void (*entry)(void*),
                                        void* arg, microsal::priority_t priority, microsal::affinity_t /*affinity*/,
                                        void* stack, microsal::stack_size_t stack_bytes, const char* name) noexcept
    {
        if (handle == nullptr || entry == nullptr || stack == nullptr || stack_bytes == 0U)
        {
            return microsal::error_code::invalid_argument;
        }
        if (handle->native != nullptr)
        {
            return microsal::error_code::already_exists;
        }
        OS_TASK* t = pool_acquire(eos_tasks, eos_task_used);
        if (t == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }

        const std::size_t index = eos_task_index(t);
        eos_thread_slot&  slot  = eos_thread_slots[index];
        slot.entry              = entry;
        slot.arg                = arg;
        OS_SEMAPHORE_Create(&slot.done, 0U);
        eos_notify_word[index].store(0U, std::memory_order_relaxed);
        OS_TASK_CreateEx(t, name != nullptr ? name : "osal", osal_to_embos_priority(priority), eos_thread_trampoline,
                         stack, static_cast<OS_UINT>(stack_bytes), 0U, &slot);
        handle->native = static_cast<void*>(t);
        return microsal::ok();
    }

    static bool worker_is_current(microsal::active_traits::thread_handle_t* h) noexcept
    {
        return OS_TASK_GetID() == h->native;
    }

    microsal::result osal_thread_join(microsal::active_traits::thread_handle_t* handle,
                                      microsal::tick_t                          timeout_ticks) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        if (worker_is_current(handle))
        {
            return microsal::error_code::not_supported;
        }
        auto*             t     = static_cast<OS_TASK*>(handle->native);
        const std::size_t index = eos_task_index(t);
        if (index >= OSAL_EMBOS_MAX_THREADS)
        {
            return microsal::error_code::invalid_argument;
        }
        OS_SEMAPHORE* done = &eos_thread_slots[index].done;
        if (timeout_ticks == microsal::WAIT_FOREVER)
        {
            OS_SEMAPHORE_TakeBlocked(done);
        }
        else if ((timeout_ticks == microsal::NO_WAIT)
                     ? (OS_SEMAPHORE_Take(done) == 0)
                     : !embos_timed_wait(timeout_ticks,
                                         [done](OS_TIME ticks) { return OS_SEMAPHORE_TakeTimed(done, ticks); }))
        {
            return microsal::error_code::timeout;
        }
        OS_TASK_Terminate(t);  // parked in eos_thread_trampoline, or ready to park
        OS_SEMAPHORE_Delete(done);
        pool_release(eos_tasks, eos_task_used, t);
        handle->native = nullptr;
        return microsal::ok();
    }

    microsal::result osal_thread_detach(microsal::active_traits::thread_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        return microsal::error_code::not_supported;
    }

    microsal::result osal_thread_set_priority(microsal::active_traits::thread_handle_t* handle,
                                              microsal::priority_t                      priority) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        OS_TASK_SetPriority(static_cast<OS_TASK*>(handle->native), osal_to_embos_priority(priority));
        return microsal::ok();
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
        OS_TASK_Yield();
    }

    void osal_thread_sleep_ms(std::uint32_t ms) noexcept
    {
        OS_U64 ticks = OS_TIME_Convertms2Ticks(ms);
        do
        {
            const OS_TIME chunk =
                ticks > static_cast<OS_U64>(embos_max_timeout) ? embos_max_timeout : static_cast<OS_TIME>(ticks);
            OS_TASK_Delay(chunk);
            ticks -= static_cast<OS_U64>(chunk);
        } while (ticks != 0U);
    }

    // ---------------------------------------------------------------------------
    // Mutex
    // ---------------------------------------------------------------------------

    microsal::result osal_mutex_create(microsal::active_traits::mutex_handle_t* handle, bool /*recursive*/) noexcept
    {
        OS_MUTEX* m = pool_acquire(eos_mutexes, eos_mutex_used);
        if (m == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }
        OS_MUTEX_Create(m);
        handle->native = static_cast<void*>(m);
        return microsal::ok();
    }

    microsal::result osal_mutex_destroy(microsal::active_traits::mutex_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        auto* m = static_cast<OS_MUTEX*>(handle->native);
        OS_MUTEX_Delete(m);
        pool_release(eos_mutexes, eos_mutex_used, m);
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
        auto* m = static_cast<OS_MUTEX*>(handle->native);

        // OS_MUTEX_Lock() never blocks; OS_MUTEX_LockBlocked() always does.
        if (timeout_ticks == microsal::WAIT_FOREVER)
        {
            (void)OS_MUTEX_LockBlocked(m);
            return microsal::ok();
        }
        if (timeout_ticks == microsal::NO_WAIT)
        {
            return (OS_MUTEX_Lock(m) != 0) ? microsal::ok() : microsal::error_code::would_block;
        }
        return embos_timed_wait(timeout_ticks, [m](OS_TIME ticks) { return OS_MUTEX_LockTimed(m, ticks); })
                   ? microsal::ok()
                   : microsal::error_code::timeout;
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
        OS_MUTEX_Unlock(static_cast<OS_MUTEX*>(handle->native));
        return microsal::ok();
    }

    // ---------------------------------------------------------------------------
    // Semaphore
    // ---------------------------------------------------------------------------

    microsal::result osal_semaphore_create(microsal::active_traits::semaphore_handle_t* handle, unsigned initial_count,
                                           unsigned max_count) noexcept
    {
        if (handle == nullptr || max_count == 0U || initial_count > max_count ||
            max_count > std::numeric_limits<OS_UINT>::max())
        {
            return microsal::error_code::invalid_argument;
        }
        OS_SEMAPHORE* s = pool_acquire(eos_sems, eos_sem_used);
        if (s == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }
        OS_SEMAPHORE_Create(s, static_cast<OS_UINT>(initial_count));
        handle->native                       = static_cast<void*>(s);
        eos_sem_counts[s - eos_sems].maximum = max_count;
        eos_sem_counts[s - eos_sems].count.store(initial_count, std::memory_order_relaxed);
        return microsal::ok();
    }

    microsal::result osal_semaphore_destroy(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        auto* s = static_cast<OS_SEMAPHORE*>(handle->native);
        OS_SEMAPHORE_Delete(s);
        pool_release(eos_sems, eos_sem_used, s);
        handle->native = nullptr;
        return microsal::ok();
    }

    microsal::result osal_semaphore_give(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto&      count    = eos_sem_counts[static_cast<OS_SEMAPHORE*>(handle->native) - eos_sems];
        const auto reserved = count.reserve();
        if (!reserved.ok())
        {
            return reserved;
        }
        OS_SEMAPHORE_Give(static_cast<OS_SEMAPHORE*>(handle->native));
        return microsal::ok();
    }

    microsal::result osal_semaphore_give_isr(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        return osal_semaphore_give(handle);  // embOS APIs are ISR-safe
    }

    microsal::result osal_semaphore_take(microsal::active_traits::semaphore_handle_t* handle,
                                         microsal::tick_t                             timeout_ticks) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto* s = static_cast<OS_SEMAPHORE*>(handle->native);

        // OS_SEMAPHORE_Take() never blocks; OS_SEMAPHORE_TakeBlocked() always does.
        if (timeout_ticks == microsal::WAIT_FOREVER)
        {
            OS_SEMAPHORE_TakeBlocked(s);
            eos_sem_counts[s - eos_sems].count.fetch_sub(1U, std::memory_order_relaxed);
            return microsal::ok();
        }
        if (timeout_ticks == microsal::NO_WAIT)
        {
            const OS_BOOL r = OS_SEMAPHORE_Take(s);
            if (r != 0)
            {
                eos_sem_counts[s - eos_sems].count.fetch_sub(1U, std::memory_order_relaxed);
            }
            return (r != 0) ? microsal::ok() : microsal::error_code::would_block;
        }
        const bool taken =
            embos_timed_wait(timeout_ticks, [s](OS_TIME ticks) { return OS_SEMAPHORE_TakeTimed(s, ticks); });
        if (taken)
        {
            eos_sem_counts[s - eos_sems].count.fetch_sub(1U, std::memory_order_relaxed);
        }
        return taken ? microsal::ok() : microsal::error_code::timeout;
    }

    microsal::result osal_semaphore_try_take(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        return osal_semaphore_take(handle, microsal::NO_WAIT);
    }

    // ---------------------------------------------------------------------------
    // Queue (fixed-size values in caller-owned storage)
    // ---------------------------------------------------------------------------

    microsal::result osal_queue_create(microsal::active_traits::queue_handle_t* handle, void* buffer,
                                       std::size_t item_size, std::size_t capacity) noexcept
    {
        if (handle == nullptr || buffer == nullptr || item_size == 0U || capacity == 0U ||
            capacity > std::numeric_limits<std::size_t>::max() / item_size)
        {
            return microsal::error_code::invalid_argument;
        }
        auto* slot = pool_acquire_by_used(eos_queues);
        if (slot == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }
        slot->storage   = static_cast<std::uint8_t*>(buffer);
        slot->item_size = item_size;
        slot->capacity  = capacity;
        slot->head = slot->tail = slot->count = 0U;
        handle->native                        = static_cast<void*>(slot);
        return microsal::ok();
    }

    microsal::result osal_queue_destroy(microsal::active_traits::queue_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        auto* slot = static_cast<eos_queue_slot*>(handle->native);
        pool_release_by_used(eos_queues, slot);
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
        if (item == nullptr)
        {
            return microsal::error_code::invalid_argument;
        }
        auto*         slot = static_cast<eos_queue_slot*>(handle->native);
        embos_timeout timeout{timeout_ticks};
        for (;;)
        {
            {
                eos_irq_guard guard;
                if (slot->count < slot->capacity)
                {
                    std::memcpy(slot->storage + slot->tail * slot->item_size, item, slot->item_size);
                    slot->tail = (slot->tail + 1U) % slot->capacity;
                    ++slot->count;
                    return microsal::ok();
                }
            }
            if (timeout_ticks == microsal::NO_WAIT)
            {
                return microsal::error_code::would_block;
            }
            if (timeout_ticks != microsal::WAIT_FOREVER && timeout.expired())
            {
                return microsal::error_code::timeout;
            }
            OS_TASK_Delay(1);
        }
    }

    microsal::result osal_queue_send_isr(microsal::active_traits::queue_handle_t* handle, const void* item) noexcept
    {
        return osal_queue_send(handle, item, microsal::NO_WAIT);
    }

    microsal::result osal_queue_receive(microsal::active_traits::queue_handle_t* handle, void* item,
                                        microsal::tick_t timeout_ticks) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        if (item == nullptr)
        {
            return microsal::error_code::invalid_argument;
        }
        auto*         slot = static_cast<eos_queue_slot*>(handle->native);
        embos_timeout timeout{timeout_ticks};
        for (;;)
        {
            {
                eos_irq_guard guard;
                if (slot->count != 0U)
                {
                    std::memcpy(item, slot->storage + slot->head * slot->item_size, slot->item_size);
                    slot->head = (slot->head + 1U) % slot->capacity;
                    --slot->count;
                    return microsal::ok();
                }
            }
            if (timeout_ticks == microsal::NO_WAIT)
            {
                return microsal::error_code::would_block;
            }
            if (timeout_ticks != microsal::WAIT_FOREVER && timeout.expired())
            {
                return microsal::error_code::timeout;
            }
            OS_TASK_Delay(1);
        }
    }

    microsal::result osal_queue_receive_isr(microsal::active_traits::queue_handle_t* handle, void* item) noexcept
    {
        return osal_queue_receive(handle, item, microsal::NO_WAIT);
    }

    microsal::result osal_queue_peek(microsal::active_traits::queue_handle_t* /*handle*/, void* /*item*/,
                                     microsal::tick_t /*timeout*/) noexcept
    {
        return microsal::error_code::not_supported;
    }

    std::size_t osal_queue_count(const microsal::active_traits::queue_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return 0U;
        }
        eos_irq_guard guard;
        const auto*   slot = static_cast<const eos_queue_slot*>(handle->native);
        return slot->count;
    }

    std::size_t osal_queue_free(const microsal::active_traits::queue_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return 0U;
        }
        eos_irq_guard guard;
        const auto*   slot = static_cast<const eos_queue_slot*>(handle->native);
        return slot->capacity - slot->count;
    }

    // ---------------------------------------------------------------------------
    // Timer (OS_TIMER_EX — extended timer with user context)
    // ---------------------------------------------------------------------------

    microsal::result osal_timer_create(microsal::active_traits::timer_handle_t* handle, const char* /*name*/,
                                       osal_timer_callback_t callback, void* arg, microsal::tick_t period_ticks,
                                       bool auto_reload) noexcept
    {
        if (handle == nullptr || callback == nullptr || period_ticks == 0U || period_ticks == microsal::WAIT_FOREVER ||
            period_ticks > static_cast<microsal::tick_t>(std::numeric_limits<OS_TIME>::max()))
        {
            return microsal::error_code::invalid_argument;
        }
        if (handle->native != nullptr)
        {
            return microsal::error_code::already_exists;
        }
        auto* slot = pool_acquire_by_used(eos_timers);
        if (slot == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }
        slot->fn          = callback;
        slot->arg         = arg;
        slot->period      = static_cast<OS_TIME>(period_ticks);
        slot->auto_reload = auto_reload;
        slot->callback_gate.store(false, std::memory_order_release);
        slot->ever_started.store(false, std::memory_order_relaxed);
        slot->active.store(false, std::memory_order_relaxed);

        OS_TIMER_CreateEx(&slot->tmr, eos_timer_callback, slot->period, slot);
        handle->native = static_cast<void*>(slot);
        return microsal::ok();
    }

    microsal::result osal_timer_destroy(microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        auto* slot = static_cast<eos_timer_slot*>(handle->native);
        // Native deletion is not a verified callback-dispatch barrier.
        if (slot->ever_started.load(std::memory_order_acquire))
        {
            return microsal::error_code::not_supported;
        }
        if (slot->callback_gate.exchange(true, std::memory_order_acquire))
        {
            return microsal::error_code::not_supported;
        }
        OS_TIMER_DeleteEx(&slot->tmr);
        slot->fn          = nullptr;
        slot->auto_reload = false;
        // Keep the gate closed until a subsequent create initializes this slot.
        pool_release_by_used(eos_timers, slot);
        handle->native = nullptr;
        return microsal::ok();
    }

    microsal::result osal_timer_start(microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto* slot = static_cast<eos_timer_slot*>(handle->native);
        if (slot->ever_started.exchange(true, std::memory_order_acq_rel))
        {
            return microsal::error_code::not_supported;
        }
        slot->active = true;
        OS_TIMER_SetPeriodEx(&slot->tmr, slot->period);
        OS_TIMER_StartEx(&slot->tmr);
        return microsal::ok();
    }

    microsal::result osal_timer_stop(microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto* slot = static_cast<eos_timer_slot*>(handle->native);
        if (slot->callback_gate.exchange(true, std::memory_order_acquire))
        {
            return microsal::error_code::not_supported;
        }
        slot->active = false;
        OS_TIMER_StopEx(&slot->tmr);
        slot->callback_gate.store(false, std::memory_order_release);
        return microsal::ok();
    }

    microsal::result osal_timer_reset(microsal::active_traits::timer_handle_t* handle) noexcept
    {
        const auto stopped = osal_timer_stop(handle);
        if (!stopped.ok())
        {
            return stopped;
        }
        return osal_timer_start(handle);
    }

    microsal::result osal_timer_set_period(microsal::active_traits::timer_handle_t* handle,
                                           microsal::tick_t                         new_period_ticks) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto* slot = static_cast<eos_timer_slot*>(handle->native);
        if (slot->active.load(std::memory_order_acquire))
        {
            return microsal::error_code::not_supported;
        }
        if (new_period_ticks == 0U || new_period_ticks == microsal::WAIT_FOREVER ||
            new_period_ticks > static_cast<microsal::tick_t>(std::numeric_limits<OS_TIME>::max()))
        {
            return microsal::error_code::invalid_argument;
        }
        if (slot->callback_gate.exchange(true, std::memory_order_acquire))
        {
            return microsal::error_code::not_supported;
        }
        slot->period = static_cast<OS_TIME>(new_period_ticks);
        slot->callback_gate.store(false, std::memory_order_release);
        return microsal::ok();
    }

    bool osal_timer_is_active(const microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return false;
        }
        return OS_TIMER_GetStatusEx(&static_cast<const eos_timer_slot*>(handle->native)->tmr) != 0;
    }

    // ---------------------------------------------------------------------------
    // Event flags (OS_EVENT — embOS native event object)
    // ---------------------------------------------------------------------------

    // Manual reset keeps bits set until ResetMask; GetMask* then reads without consuming.
    microsal::result osal_event_flags_create(microsal::active_traits::event_flags_handle_t* handle) noexcept
    {
        OS_EVENT* e = pool_acquire(eos_events, eos_event_used);
        if (e == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }
        OS_EVENT_CreateEx(e, OS_EVENT_RESET_MODE_MANUAL);
        handle->native = static_cast<void*>(e);
        return microsal::ok();
    }

    microsal::result osal_event_flags_destroy(microsal::active_traits::event_flags_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        auto* e = static_cast<OS_EVENT*>(handle->native);
        OS_EVENT_Delete(e);
        pool_release(eos_events, eos_event_used, e);
        handle->native = nullptr;
        return microsal::ok();
    }

    microsal::result osal_event_flags_set(microsal::active_traits::event_flags_handle_t* handle,
                                          microsal::event_bits_t                         bits) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto*         e = static_cast<OS_EVENT*>(handle->native);
        eos_irq_guard guard;
        OS_EVENT_SetMask(e, static_cast<OS_TASKEVENT>(bits));
        auto* waiter = eos_waiters[e - eos_events];
        if (waiter != nullptr)
        {
            const auto snapshot = OS_EVENT_GetMask(e, ~static_cast<OS_TASKEVENT>(0U));
            for (; waiter != nullptr; waiter = waiter->next)
            {
                if ((snapshot & waiter->mask) == waiter->mask)
                    OS_EVENT_SetMask(&waiter->ready, 1U);
            }
        }
        return microsal::ok();
    }

    microsal::result osal_event_flags_clear(microsal::active_traits::event_flags_handle_t* handle,
                                            microsal::event_bits_t                         bits) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        OS_EVENT_ResetMask(static_cast<OS_EVENT*>(handle->native), static_cast<OS_TASKEVENT>(bits));
        return microsal::ok();
    }

    microsal::event_bits_t osal_event_flags_get(const microsal::active_traits::event_flags_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return 0U;
        }
        // GetMask takes a non-const pointer but does not consume bits in manual reset mode.
        auto* e = const_cast<OS_EVENT*>(static_cast<const OS_EVENT*>(handle->native));
        return static_cast<microsal::event_bits_t>(OS_EVENT_GetMask(e, ~static_cast<OS_TASKEVENT>(0U)));
    }

    microsal::result osal_event_flags_wait_any(microsal::active_traits::event_flags_handle_t* handle,
                                               microsal::event_bits_t bits, microsal::event_bits_t* actual,
                                               bool clear_on_exit, microsal::tick_t timeout) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto*        e    = static_cast<OS_EVENT*>(handle->native);
        const auto   mask = static_cast<OS_TASKEVENT>(bits);
        OS_TASKEVENT got  = 0U;

        if (timeout == microsal::NO_WAIT)
        {
            got = OS_EVENT_GetMask(e, mask);
        }
        else if (timeout == microsal::WAIT_FOREVER)
        {
            got = OS_EVENT_GetMaskBlocked(e, mask);
        }
        else
        {
            (void)embos_timed_wait(timeout,
                                   [e, mask, &got](OS_TIME ticks)
                                   {
                                       got = OS_EVENT_GetMaskTimed(e, mask, ticks);
                                       return got;
                                   });
        }

        if (got == 0U)
        {
            return microsal::error_code::timeout;
        }
        if (actual != nullptr)
        {
            *actual = static_cast<microsal::event_bits_t>(got);
        }
        if (clear_on_exit)
        {
            OS_EVENT_ResetMask(e, got);
        }
        return microsal::ok();
    }

    // Native mask mode is shared by wait_any and wait_all. Latch complete snapshots independently.
    microsal::result osal_event_flags_wait_all(microsal::active_traits::event_flags_handle_t* handle,
                                               microsal::event_bits_t bits, microsal::event_bits_t* actual,
                                               bool clear_on_exit, microsal::tick_t timeout) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto*      e    = static_cast<OS_EVENT*>(handle->native);
        const auto mask = static_cast<OS_TASKEVENT>(bits);
        if ((OS_EVENT_GetMask(e, mask) & mask) != mask)
        {
            if (timeout == microsal::NO_WAIT)
                return microsal::error_code::timeout;

            eos_all_waiter waiter{mask};
            OS_EVENT_CreateEx(&waiter.ready, OS_EVENT_RESET_MODE_MANUAL);
            auto& head = eos_waiters[e - eos_events];
            bool  matched;
            {
                eos_irq_guard guard;
                // Recheck and register atomically so a post cannot slip between them.
                matched = (OS_EVENT_GetMask(e, mask) & mask) == mask;
                if (!matched)
                {
                    waiter.next = head;
                    head        = &waiter;
                }
            }
            if (!matched)
            {
                if (timeout == microsal::WAIT_FOREVER)
                    matched = OS_EVENT_GetMaskBlocked(&waiter.ready, 1U) != 0U;
                else
                    matched = embos_timed_wait(timeout, [&waiter](OS_TIME ticks)
                                               { return OS_EVENT_GetMaskTimed(&waiter.ready, 1U, ticks); });

                eos_irq_guard guard;
                auto**        link = &head;
                while (*link != &waiter)
                    link = &(*link)->next;
                *link = waiter.next;
            }
            OS_EVENT_Delete(&waiter.ready);
            if (!matched)
                return microsal::error_code::timeout;
        }

        if (actual != nullptr)
        {
            *actual = static_cast<microsal::event_bits_t>(mask);
        }
        if (clear_on_exit)
        {
            OS_EVENT_ResetMask(e, mask);
        }
        return microsal::ok();
    }

    microsal::result osal_event_flags_set_isr(microsal::active_traits::event_flags_handle_t* handle,
                                              microsal::event_bits_t                         bits) noexcept
    {
        return osal_event_flags_set(handle, bits);  // embOS API calls are ISR-safe
    }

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

    // Same contract as FreeRTOS eSetValueWithOverwrite: the value replaces the word and always marks it pending,
    // so a zero value still wakes the waiter. Application task-event bits other than the reserved one are untouched.
    microsal::result osal_task_notify(microsal::active_traits::thread_handle_t* handle, std::uint32_t value) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto* const task = static_cast<OS_TASK*>(handle->native);
        auto* const word = eos_notify_word_of(task);
        if (word == nullptr)
        {
            return microsal::error_code::invalid_argument;
        }
        eos_irq_guard guard;  // word and pending bit change together relative to the waiter's entry clear
        word->store(value, std::memory_order_release);
        OS_TASKEVENT_Set(task, eos_notify_pending);
        return microsal::ok();
    }

    // The ISR must bracket embOS calls with OS_INT_Enter()/OS_INT_Leave().
    microsal::result osal_task_notify_isr(microsal::active_traits::thread_handle_t* handle,
                                          std::uint32_t                             value) noexcept
    {
        return osal_task_notify(handle, value);
    }

    // Mirrors xTaskNotifyWait: entry bits clear only when nothing is pending, value_out is written even on timeout,
    // and exit bits clear only after a notification is received.
    microsal::result osal_task_notify_wait(std::uint32_t clear_on_entry, std::uint32_t clear_on_exit,
                                           std::uint32_t* value_out, microsal::tick_t timeout_ticks) noexcept
    {
        auto* const word = eos_notify_word_of(OS_TASK_GetID());
        if (word == nullptr)
        {
            return microsal::error_code::not_supported;
        }
        {
            eos_irq_guard guard;
            if ((OS_TASKEVENT_Get(nullptr) & eos_notify_pending) == 0U)
            {
                word->store(word->load(std::memory_order_relaxed) & ~clear_on_entry, std::memory_order_relaxed);
            }
        }
        OS_TASKEVENT got = 0U;
        if (timeout_ticks != microsal::NO_WAIT)
        {
            if (timeout_ticks == microsal::WAIT_FOREVER)
            {
                got = OS_TASKEVENT_GetSingleBlocked(eos_notify_pending);
            }
            else
            {
                (void)embos_timed_wait(timeout_ticks,
                                       [&got](OS_TIME ticks)
                                       {
                                           got = OS_TASKEVENT_GetSingleTimed(eos_notify_pending, ticks);
                                           return got;
                                       });
            }
        }
        eos_irq_guard guard;
        // GetSingle* already consumed the bit; ClearEx also folds in a notify posted since the wake.
        got |= OS_TASKEVENT_ClearEx(nullptr, eos_notify_pending);
        const std::uint32_t value = word->load(std::memory_order_acquire);
        if (value_out != nullptr)
        {
            *value_out = value;
        }
        if ((got & eos_notify_pending) == 0U)
        {
            return microsal::error_code::timeout;
        }
        word->store(value & ~clear_on_exit, std::memory_order_relaxed);
        return microsal::ok();
    }

}  // extern "C"
