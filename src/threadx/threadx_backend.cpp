// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file threadx_backend.cpp
/// @brief Azure RTOS ThreadX implementation of all OSAL C-linkage functions
/// @details Maps every osal_* function to the Native ThreadX API (tx_api.h).
///
///          All kernel objects are held in static pools.
///          Dynamic allocation is never used.
///
///          Recursive mutex: ThreadX mutex DOES support recursive locking
///          when created with TX_INHERIT (priority inheritance).  A second
///          create flag TX_NO_INHERIT disables inheritance; we use TX_INHERIT
///          always and allow recursive lock tracking.
///
///          ThreadX schedules periodic reactivation. Expiration inputs identify a slot generation.
///
#ifndef OSAL_BACKEND_THREADX
#define OSAL_BACKEND_THREADX
#endif
#include <microsal/microsal.hpp>

#include "../common/priority_mapping.hpp"
#include "../common/tick_extender.hpp"

#include <tx_api.h>
#ifdef TX_TIMER_PROCESS_IN_ISR
#error "MicrOSAL ThreadX requires timer-thread dispatch for work queue submission"
#endif
#include <atomic>
#include <cassert>
#include <cstring>
#include <limits>

// ---------------------------------------------------------------------------
// Pool sizes
// ---------------------------------------------------------------------------
#define OSAL_TX_MAX_THREADS 8
#define OSAL_TX_MAX_MUTEXES 16
#define OSAL_TX_MAX_SEMS 16
#ifndef OSAL_TX_MAX_QUEUES
#define OSAL_TX_MAX_QUEUES 8
#endif
#ifndef OSAL_TX_MAX_QUEUE_WORDS
#define OSAL_TX_MAX_QUEUE_WORDS 256
#endif
static_assert(OSAL_TX_MAX_QUEUE_WORDS > 0 && OSAL_TX_MAX_QUEUE_WORDS <= 256 && OSAL_TX_MAX_QUEUES > 0);
#define OSAL_TX_MAX_TIMERS 8
#define OSAL_TX_MAX_EVTGRPS 8

// ---------------------------------------------------------------------------
// Static object pools
// ---------------------------------------------------------------------------
namespace
{

TX_THREAD         tx_threads[OSAL_TX_MAX_THREADS];
std::atomic<bool> tx_thread_used[OSAL_TX_MAX_THREADS];
struct tx_thread_ctx
{
    void (*entry)(void*){};
    void* arg{};
};
tx_thread_ctx     tx_thread_ctxs[OSAL_TX_MAX_THREADS];
TX_MUTEX          tx_mutexes[OSAL_TX_MAX_MUTEXES];
std::atomic<bool> tx_mutex_used[OSAL_TX_MAX_MUTEXES];
TX_SEMAPHORE      tx_sems[OSAL_TX_MAX_SEMS];
std::atomic<bool> tx_sem_used[OSAL_TX_MAX_SEMS];
unsigned          tx_sem_max[OSAL_TX_MAX_SEMS];
TX_QUEUE          tx_queues[OSAL_TX_MAX_QUEUES];
std::atomic<bool> tx_queue_used[OSAL_TX_MAX_QUEUES];
ULONG             tx_queue_storage[OSAL_TX_MAX_QUEUES][OSAL_TX_MAX_QUEUE_WORDS];
std::size_t       tx_queue_item_size[OSAL_TX_MAX_QUEUES];
TX_TIMER          tx_timers[OSAL_TX_MAX_TIMERS];
std::atomic<bool> tx_timer_used[OSAL_TX_MAX_TIMERS];
static_assert(std::atomic<ULONG>::is_always_lock_free);
TX_EVENT_FLAGS_GROUP tx_evtgrps[OSAL_TX_MAX_EVTGRPS];
std::atomic<bool>    tx_evtgrp_used[OSAL_TX_MAX_EVTGRPS];
static_assert(std::atomic<bool>::is_always_lock_free);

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

// ---------------------------------------------------------------------------
// Internal helpers
// ---------------------------------------------------------------------------

void tx_thread_entry(ULONG index) noexcept
{
    const auto& ctx = tx_thread_ctxs[index];
    ctx.entry(ctx.arg);
}

constexpr UINT osal_to_tx_priority(microsal::priority_t p) noexcept
{
    const UINT tx_max = TX_MAX_PRIORITIES - 1U;
    return tx_max - static_cast<UINT>(microsal::detail::osal_priority_to_step(p, static_cast<int>(tx_max)));
}

constexpr ULONG to_tx_ticks(microsal::tick_t t) noexcept
{
    if (t == microsal::WAIT_FOREVER)
    {
        return TX_WAIT_FOREVER;
    }
    if (t == microsal::NO_WAIT)
    {
        return TX_NO_WAIT;
    }
    return static_cast<ULONG>(t);  // NOLINT(bugprone-narrowing-conversions,cppcoreguidelines-narrowing-conversions)
}

#define TX_THREAD_PTR(h) static_cast<TX_THREAD*>((h)->native)
#define TX_MUTEX_PTR(h) static_cast<TX_MUTEX*>((h)->native)
#define TX_SEM_PTR(h) static_cast<TX_SEMAPHORE*>((h)->native)
#define TX_QUEUE_PTR(h) static_cast<TX_QUEUE*>((h)->native)
#define TX_TIMER_PTR(h) static_cast<TX_TIMER*>((h)->native)
#define TX_EVT_PTR(h) static_cast<TX_EVENT_FLAGS_GROUP*>((h)->native)

// ---------------------------------------------------------------------------
// Timer callback context
// ---------------------------------------------------------------------------
struct tx_timer_ctx
{
    osal_timer_callback_t fn{};
    void*                 arg{};
    ULONG                 period{};  ///< 0 = one-shot
    ULONG                 token{};
    std::atomic<ULONG>    gate{};
    ULONG                 initial{};
};
tx_timer_ctx tx_timer_ctxs[OSAL_TX_MAX_TIMERS];
// ThreadX serializes expirations on one kernel thread. It cannot suspend
// on the work queue mutex, even if the requested wait would be uncontended.
std::atomic<TX_THREAD*> dispatch_thread{};
static_assert(std::atomic<TX_THREAD*>::is_always_lock_free);

// tx_time_get() is a ULONG that wraps (about 49.7 days at 1 kHz with 32 bits); see tick_extender.hpp for the
// once-per-half-wrap read requirement. Setting the tick backwards with tx_time_set() reads as a forward wrap.
microsal::detail::tick_extender<ULONG> tx_clock;

std::uint64_t tx_extended_ticks() noexcept
{
    return tx_clock.now([] { return tx_time_get(); });
}

}  // namespace

extern "C"
{
    // ---------------------------------------------------------------------------
    // Clock
    // ---------------------------------------------------------------------------

    std::int64_t osal_clock_monotonic_ms() noexcept
    {
        return microsal::detail::ticks_to_ms(tx_extended_ticks(), TX_TIMER_TICKS_PER_SECOND);
    }

    std::int64_t osal_clock_system_ms() noexcept
    {
        return osal_clock_monotonic_ms();
    }

    microsal::tick_t osal_clock_ticks() noexcept
    {
        return static_cast<microsal::tick_t>(tx_extended_ticks());
    }

    std::uint32_t osal_clock_tick_period_us() noexcept
    {
        return static_cast<std::uint32_t>(1'000'000U / TX_TIMER_TICKS_PER_SECOND);
    }

    // ---------------------------------------------------------------------------
    // Thread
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
        TX_THREAD* t = pool_acquire(tx_threads, tx_thread_used);
        if (t == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }

        const auto index      = static_cast<ULONG>(t - tx_threads);
        tx_thread_ctxs[index] = {entry, arg};
        const UINT prio       = osal_to_tx_priority(priority);
        const UINT rc =
            tx_thread_create(t, const_cast<CHAR*>(name != nullptr ? name : "osal"), tx_thread_entry, index, stack,
                             static_cast<ULONG>(stack_bytes), prio, prio, TX_NO_TIME_SLICE, TX_AUTO_START);

        if (rc != TX_SUCCESS)
        {
            pool_release(tx_threads, tx_thread_used, t);
            return microsal::error_code::out_of_resources;
        }
        handle->native = static_cast<void*>(t);
        return microsal::ok();
    }

    static bool worker_is_current(microsal::active_traits::thread_handle_t* h) noexcept
    {
        return tx_thread_identify() == TX_THREAD_PTR(h);
    }

    microsal::result osal_thread_join(microsal::active_traits::thread_handle_t* handle,
                                      microsal::tick_t                          timeout) noexcept
    {
        if (!handle || !handle->native)
        {
            return microsal::error_code::not_initialized;
        }
        if (worker_is_current(handle))
        {
            return microsal::error_code::not_supported;
        }
        TX_THREAD* t = TX_THREAD_PTR(handle);
        if (timeout != microsal::WAIT_FOREVER)
        {
            return microsal::error_code::not_supported;
        }
        // Sleep between observations so lower-priority workers can finish.
        for (;;)
        {
            UINT state{};
            if (tx_thread_info_get(t, nullptr, &state, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr) !=
                TX_SUCCESS)
            {
                return microsal::error_code::unknown;
            }
            if (state == TX_COMPLETED)
            {
                break;
            }
            if (state == TX_TERMINATED || tx_thread_sleep(1U) != TX_SUCCESS)
            {
                return microsal::error_code::unknown;
            }
        }
        if (tx_thread_delete(t) != TX_SUCCESS)
        {
            return microsal::error_code::unknown;
        }
        pool_release(tx_threads, tx_thread_used, t);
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
        UINT       old_prio;
        const UINT rc = tx_thread_priority_change(TX_THREAD_PTR(handle), osal_to_tx_priority(priority), &old_prio);
        return (rc == TX_SUCCESS) ? microsal::ok() : microsal::error_code::unknown;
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
        tx_thread_relinquish();
    }

    void osal_thread_sleep_ms(std::uint32_t ms) noexcept
    {
        const ULONG ticks = (static_cast<ULONG>(ms) * TX_TIMER_TICKS_PER_SECOND) / 1000U;
        tx_thread_sleep(ticks == 0U ? 1U : ticks);
    }

    // ---------------------------------------------------------------------------
    // Mutex (TX_MUTEX with priority inheritance)
    // ---------------------------------------------------------------------------

    microsal::result osal_mutex_create(microsal::active_traits::mutex_handle_t* handle, bool /*recursive*/) noexcept
    {
        TX_MUTEX* m = pool_acquire(tx_mutexes, tx_mutex_used);
        if (m == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }

        // TX_INHERIT enables priority inheritance AND recursive locking.
        const UINT rc = tx_mutex_create(m, const_cast<CHAR*>("m"), TX_INHERIT);
        if (rc != TX_SUCCESS)
        {
            pool_release(tx_mutexes, tx_mutex_used, m);
            return microsal::error_code::out_of_resources;
        }
        handle->native = static_cast<void*>(m);
        return microsal::ok();
    }

    microsal::result osal_mutex_destroy(microsal::active_traits::mutex_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        if (tx_mutex_delete(TX_MUTEX_PTR(handle)) != TX_SUCCESS)
        {
            return microsal::error_code::unknown;
        }
        pool_release(tx_mutexes, tx_mutex_used, TX_MUTEX_PTR(handle));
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
        auto* dispatcher = dispatch_thread.load(std::memory_order_acquire);
        if (dispatcher && tx_thread_identify() == dispatcher)
        {
            timeout_ticks = microsal::NO_WAIT;
        }
        const UINT rc = tx_mutex_get(TX_MUTEX_PTR(handle), to_tx_ticks(timeout_ticks));
        if (rc == TX_SUCCESS)
        {
            return microsal::ok();
        }
        if (rc == TX_NOT_AVAILABLE)
        {
            return timeout_ticks == microsal::NO_WAIT ? microsal::error_code::would_block
                                                      : microsal::error_code::timeout;
        }
        return microsal::error_code::unknown;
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
        const UINT rc = tx_mutex_put(TX_MUTEX_PTR(handle));
        return (rc == TX_SUCCESS) ? microsal::ok() : microsal::error_code::not_owner;
    }

    // ---------------------------------------------------------------------------
    // Semaphore
    // ---------------------------------------------------------------------------

    microsal::result osal_semaphore_create(microsal::active_traits::semaphore_handle_t* handle, unsigned initial_count,
                                           unsigned max_count) noexcept
    {
        if (handle == nullptr || max_count == 0U || initial_count > max_count)
        {
            return microsal::error_code::invalid_argument;
        }
        TX_SEMAPHORE* s = pool_acquire(tx_sems, tx_sem_used);
        if (s == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }
        const UINT rc = tx_semaphore_create(s, const_cast<CHAR*>("s"), static_cast<ULONG>(initial_count));
        if (rc != TX_SUCCESS)
        {
            pool_release(tx_sems, tx_sem_used, s);
            return microsal::error_code::out_of_resources;
        }
        handle->native          = static_cast<void*>(s);
        tx_sem_max[s - tx_sems] = max_count;
        return microsal::ok();
    }

    microsal::result osal_semaphore_destroy(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        if (tx_semaphore_delete(TX_SEM_PTR(handle)) != TX_SUCCESS)
        {
            return microsal::error_code::unknown;
        }
        pool_release(tx_sems, tx_sem_used, TX_SEM_PTR(handle));
        handle->native = nullptr;
        return microsal::ok();
    }

    microsal::result osal_semaphore_give(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        const UINT rc = tx_semaphore_ceiling_put(TX_SEM_PTR(handle), tx_sem_max[TX_SEM_PTR(handle) - tx_sems]);
        return rc == TX_SUCCESS ? microsal::ok() : microsal::error_code::overflow;
    }

    microsal::result osal_semaphore_give_isr(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        return osal_semaphore_give(handle);  // tx_semaphore_put is ISR-safe
    }

    microsal::result osal_semaphore_take(microsal::active_traits::semaphore_handle_t* handle,
                                         microsal::tick_t                             timeout_ticks) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        const UINT rc = tx_semaphore_get(TX_SEM_PTR(handle), to_tx_ticks(timeout_ticks));
        if (rc == TX_NO_INSTANCE)
        {
            return timeout_ticks == microsal::NO_WAIT ? microsal::error_code::would_block
                                                      : microsal::error_code::timeout;
        }
        return rc == TX_SUCCESS ? microsal::ok() : microsal::error_code::unknown;
    }

    microsal::result osal_semaphore_try_take(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        return osal_semaphore_take(handle, microsal::NO_WAIT);
    }

    // ---------------------------------------------------------------------------
    // Queue (TX_QUEUE — works with 32-bit word items)
    // ---------------------------------------------------------------------------

    microsal::result osal_queue_create(microsal::active_traits::queue_handle_t* handle, void* buffer,
                                       std::size_t item_size, std::size_t capacity) noexcept
    {
        if (handle == nullptr || buffer == nullptr || item_size == 0U || capacity == 0U)
        {
            return microsal::error_code::invalid_argument;
        }
        if (item_size > 16U * sizeof(ULONG))
        {
            return microsal::error_code::not_supported;
        }
        const UINT msg_size_words = static_cast<UINT>((item_size + sizeof(ULONG) - 1U) / sizeof(ULONG));
        if (capacity > OSAL_TX_MAX_QUEUE_WORDS / msg_size_words)
        {
            return microsal::error_code::out_of_resources;
        }
        TX_QUEUE* q = pool_acquire(tx_queues, tx_queue_used);
        if (q == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }

        const auto idx          = static_cast<std::size_t>(q - tx_queues);
        tx_queue_item_size[idx] = item_size;
        const UINT rc           = tx_queue_create(q, const_cast<CHAR*>("q"), msg_size_words, tx_queue_storage[idx],
                                                  static_cast<ULONG>(capacity * msg_size_words * sizeof(ULONG)));

        if (rc != TX_SUCCESS)
        {
            pool_release(tx_queues, tx_queue_used, q);
            return microsal::error_code::out_of_resources;
        }
        handle->native = static_cast<void*>(q);
        return microsal::ok();
    }

    microsal::result osal_queue_destroy(microsal::active_traits::queue_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        if (tx_queue_delete(TX_QUEUE_PTR(handle)) != TX_SUCCESS)
        {
            return microsal::error_code::unknown;
        }
        pool_release(tx_queues, tx_queue_used, TX_QUEUE_PTR(handle));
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
        ULONG message[16]{};
        std::memcpy(message, item, tx_queue_item_size[TX_QUEUE_PTR(handle) - tx_queues]);
        const UINT rc = tx_queue_send(TX_QUEUE_PTR(handle), message, to_tx_ticks(timeout_ticks));
        if (rc == TX_QUEUE_FULL)
        {
            return timeout_ticks == microsal::NO_WAIT ? microsal::error_code::would_block
                                                      : microsal::error_code::timeout;
        }
        return rc == TX_SUCCESS ? microsal::ok() : microsal::error_code::unknown;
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
        ULONG      message[16]{};
        const UINT rc = tx_queue_receive(TX_QUEUE_PTR(handle), message, to_tx_ticks(timeout_ticks));
        if (rc == TX_SUCCESS)
        {
            std::memcpy(item, message, tx_queue_item_size[TX_QUEUE_PTR(handle) - tx_queues]);
        }
        if (rc == TX_QUEUE_EMPTY)
        {
            return timeout_ticks == microsal::NO_WAIT ? microsal::error_code::would_block
                                                      : microsal::error_code::timeout;
        }
        return rc == TX_SUCCESS ? microsal::ok() : microsal::error_code::unknown;
    }

    microsal::result osal_queue_receive_isr(microsal::active_traits::queue_handle_t* handle, void* item) noexcept
    {
        return osal_queue_receive(handle, item, microsal::NO_WAIT);
    }

    microsal::result osal_queue_peek(microsal::active_traits::queue_handle_t* handle, void* item,
                                     microsal::tick_t /*timeout_ticks*/) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        (void)item;
        return microsal::error_code::not_supported;
    }

    std::size_t osal_queue_count(const microsal::active_traits::queue_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return 0U;
        }
        ULONG      enqueued  = 0U;
        ULONG      available = 0U;
        ULONG      suspended = 0U;
        TX_THREAD* first     = nullptr;
        TX_QUEUE*  next      = nullptr;
        tx_queue_info_get(const_cast<TX_QUEUE*>(TX_QUEUE_PTR(handle)), nullptr, &enqueued, &available, &first,
                          &suspended, &next);
        return static_cast<std::size_t>(enqueued);
    }

    std::size_t osal_queue_free(const microsal::active_traits::queue_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return 0U;
        }
        ULONG      enqueued  = 0U;
        ULONG      available = 0U;
        ULONG      suspended = 0U;
        TX_THREAD* first     = nullptr;
        TX_QUEUE*  next      = nullptr;
        tx_queue_info_get(const_cast<TX_QUEUE*>(TX_QUEUE_PTR(handle)), nullptr, &enqueued, &available, &first,
                          &suspended, &next);
        return static_cast<std::size_t>(available);
    }

    // ---------------------------------------------------------------------------
    // Timer (TX_TIMER)
    // ---------------------------------------------------------------------------

    namespace
    {

    // ThreadX can copy the expiration input before delete. Only the exact
    // generation may read the callback. Bit zero pins it until return.
    void tx_timer_expiry(ULONG token) noexcept
    {
        auto& ctx      = tx_timer_ctxs[(token / 2U) % OSAL_TX_MAX_TIMERS];
        ULONG expected = token;
        if (ctx.gate.compare_exchange_strong(expected, token | 1U, std::memory_order_acquire))
        {
            dispatch_thread.store(tx_thread_identify(), std::memory_order_release);
            ctx.fn(ctx.arg);
            dispatch_thread.store(nullptr, std::memory_order_release);
            ctx.gate.store(token, std::memory_order_release);
        }
    }

    }  // namespace

    microsal::result osal_timer_create(microsal::active_traits::timer_handle_t* handle, const char* name,
                                       osal_timer_callback_t callback, void* arg, microsal::tick_t period_ticks,
                                       bool auto_reload) noexcept
    {
        if (handle == nullptr || callback == nullptr || period_ticks == 0U || period_ticks == microsal::WAIT_FOREVER ||
            period_ticks > std::numeric_limits<ULONG>::max())
        {
            return microsal::error_code::invalid_argument;
        }
        if (handle->native != nullptr)
        {
            return microsal::error_code::already_exists;
        }
        TX_TIMER* t = pool_acquire(tx_timers, tx_timer_used);
        if (t == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }

        const auto      ctx_idx       = static_cast<ULONG>(t - tx_timers);
        auto&           ctx           = tx_timer_ctxs[ctx_idx];
        constexpr ULONG stride        = 2UL * OSAL_TX_MAX_TIMERS;
        ctx.token                     = ctx.token == 0U ? stride + 2UL * ctx_idx : ctx.token + stride;
        tx_timer_ctxs[ctx_idx].fn     = callback;
        tx_timer_ctxs[ctx_idx].arg    = arg;
        tx_timer_ctxs[ctx_idx].period = auto_reload ? static_cast<ULONG>(period_ticks) : 0U;

        tx_timer_ctxs[ctx_idx].initial = static_cast<ULONG>(period_ticks);

        const ULONG reschedule = auto_reload ? static_cast<ULONG>(period_ticks) : 0U;
        const UINT  rc = tx_timer_create(t, const_cast<CHAR*>(name != nullptr ? name : "t"), tx_timer_expiry, ctx.token,
                                         static_cast<ULONG>(period_ticks), reschedule, TX_NO_ACTIVATE);

        if (rc != TX_SUCCESS)
        {
            ctx.fn = nullptr;
            ctx.token -= stride;
            pool_release(tx_timers, tx_timer_used, t);
            return microsal::error_code::out_of_resources;
        }
        ctx.gate.store(ctx.token, std::memory_order_release);
        handle->native = static_cast<void*>(t);
        return microsal::ok();
    }

    microsal::result osal_timer_destroy(microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        auto* timer    = TX_TIMER_PTR(handle);
        auto& ctx      = tx_timer_ctxs[timer - tx_timers];
        ULONG expected = ctx.token;
        if (!ctx.gate.compare_exchange_strong(expected, 0U, std::memory_order_acq_rel))
        {
            return microsal::error_code::would_block;
        }
        if (tx_timer_delete(timer) != TX_SUCCESS)
        {
            ctx.gate.store(ctx.token, std::memory_order_release);
            return microsal::error_code::unknown;
        }
        ctx.fn  = nullptr;
        ctx.arg = nullptr;
        // Retire exhausted slots permanently rather than alias an old input.
        if (ctx.token <= std::numeric_limits<ULONG>::max() - 2UL * OSAL_TX_MAX_TIMERS)
        {
            pool_release(tx_timers, tx_timer_used, timer);
        }
        handle->native = nullptr;
        return microsal::ok();
    }

    microsal::result osal_timer_start(microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        UINT active = TX_FALSE;
        if (tx_timer_info_get(TX_TIMER_PTR(handle), nullptr, &active, nullptr, nullptr, nullptr) != TX_SUCCESS)
        {
            return microsal::error_code::unknown;
        }
        if (active == TX_TRUE)
        {
            return microsal::ok();
        }
        const auto& ctx = tx_timer_ctxs[TX_TIMER_PTR(handle) - tx_timers];
        if (tx_timer_change(TX_TIMER_PTR(handle), ctx.initial, ctx.period) != TX_SUCCESS)
        {
            return microsal::error_code::unknown;
        }
        return tx_timer_activate(TX_TIMER_PTR(handle)) == TX_SUCCESS ? microsal::ok() : microsal::error_code::unknown;
    }

    microsal::result osal_timer_stop(microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        return tx_timer_deactivate(TX_TIMER_PTR(handle)) == TX_SUCCESS ? microsal::ok() : microsal::error_code::unknown;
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
        if (new_period_ticks == 0U || new_period_ticks == microsal::WAIT_FOREVER ||
            new_period_ticks > std::numeric_limits<ULONG>::max())
        {
            return microsal::error_code::invalid_argument;
        }
        auto& ctx    = tx_timer_ctxs[TX_TIMER_PTR(handle) - tx_timers];
        UINT  active = TX_FALSE;
        if (tx_timer_info_get(TX_TIMER_PTR(handle), nullptr, &active, nullptr, nullptr, nullptr) != TX_SUCCESS ||
            tx_timer_deactivate(TX_TIMER_PTR(handle)) != TX_SUCCESS)
        {
            return microsal::error_code::unknown;
        }
        const ULONG next = static_cast<ULONG>(new_period_ticks);
        const UINT  rc =
            tx_timer_change(TX_TIMER_PTR(handle), next, ctx.period == 0U ? 0U : static_cast<ULONG>(new_period_ticks));
        if (rc == TX_SUCCESS)
        {
            if (ctx.period != 0U)
            {
                ctx.period = static_cast<ULONG>(new_period_ticks);
            }
            ctx.initial = static_cast<ULONG>(new_period_ticks);
            return active != TX_TRUE || tx_timer_activate(TX_TIMER_PTR(handle)) == TX_SUCCESS
                       ? microsal::ok()
                       : microsal::error_code::unknown;
        }
        return microsal::error_code::unknown;
    }

    bool osal_timer_is_active(const microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return false;
        }
        UINT active_flag = TX_FALSE;
        tx_timer_info_get(const_cast<TX_TIMER*>(TX_TIMER_PTR(handle)), nullptr, &active_flag, nullptr, nullptr,
                          nullptr);
        return active_flag == TX_TRUE;
    }

    // ---------------------------------------------------------------------------
    // Event flags (native TX_EVENT_FLAGS_GROUP)
    // ---------------------------------------------------------------------------

    microsal::result osal_event_flags_create(microsal::active_traits::event_flags_handle_t* handle) noexcept
    {
        TX_EVENT_FLAGS_GROUP* e = pool_acquire(tx_evtgrps, tx_evtgrp_used);
        if (e == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }
        const UINT rc = tx_event_flags_create(e, const_cast<CHAR*>("ef"));
        if (rc != TX_SUCCESS)
        {
            pool_release(tx_evtgrps, tx_evtgrp_used, e);
            return microsal::error_code::out_of_resources;
        }
        handle->native = static_cast<void*>(e);
        return microsal::ok();
    }

    microsal::result osal_event_flags_destroy(microsal::active_traits::event_flags_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        if (tx_event_flags_delete(TX_EVT_PTR(handle)) != TX_SUCCESS)
        {
            return microsal::error_code::unknown;
        }
        pool_release(tx_evtgrps, tx_evtgrp_used, TX_EVT_PTR(handle));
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
        const UINT rc = tx_event_flags_set(TX_EVT_PTR(handle), static_cast<ULONG>(bits), TX_OR);
        return (rc == TX_SUCCESS) ? microsal::ok() : microsal::error_code::unknown;
    }

    microsal::result osal_event_flags_clear(microsal::active_traits::event_flags_handle_t* handle,
                                            microsal::event_bits_t                         bits) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        // ThreadX clear: set with AND and the inverse.
        const UINT rc = tx_event_flags_set(TX_EVT_PTR(handle), static_cast<ULONG>(~bits), TX_AND);
        return (rc == TX_SUCCESS) ? microsal::ok() : microsal::error_code::unknown;
    }

    microsal::event_bits_t osal_event_flags_get(const microsal::active_traits::event_flags_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return 0U;
        }
        ULONG actual = 0U;
        tx_event_flags_get(const_cast<TX_EVENT_FLAGS_GROUP*>(TX_EVT_PTR(handle)), 0xFFFFFFFFUL, TX_OR, &actual,
                           TX_NO_WAIT);
        return static_cast<microsal::event_bits_t>(actual);
    }

    namespace
    {

    microsal::result tx_event_wait_impl(microsal::active_traits::event_flags_handle_t* handle,
                                        microsal::event_bits_t wait_bits, microsal::event_bits_t* actual_bits,
                                        bool clear_on_exit, bool all, microsal::tick_t timeout_ticks) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        UINT get_option = all ? TX_AND : TX_OR;
        if (clear_on_exit)
        {
            get_option = all ? TX_AND_CLEAR : TX_OR_CLEAR;
        }

        ULONG      actual = 0U;
        const UINT rc     = tx_event_flags_get(TX_EVT_PTR(handle), static_cast<ULONG>(wait_bits), get_option, &actual,
                                               to_tx_ticks(timeout_ticks));

        if (actual_bits != nullptr)
        {
            *actual_bits = static_cast<microsal::event_bits_t>(actual);
        }
        return (rc == TX_SUCCESS) ? microsal::ok() : microsal::error_code::timeout;
    }

    }  // namespace

    microsal::result osal_event_flags_wait_any(microsal::active_traits::event_flags_handle_t* handle,
                                               microsal::event_bits_t wait_bits, microsal::event_bits_t* actual_bits,
                                               bool clear_on_exit, microsal::tick_t timeout_ticks) noexcept
    {
        return tx_event_wait_impl(handle, wait_bits, actual_bits, clear_on_exit, false, timeout_ticks);
    }

    microsal::result osal_event_flags_wait_all(microsal::active_traits::event_flags_handle_t* handle,
                                               microsal::event_bits_t wait_bits, microsal::event_bits_t* actual_bits,
                                               bool clear_on_exit, microsal::tick_t timeout_ticks) noexcept
    {
        return tx_event_wait_impl(handle, wait_bits, actual_bits, clear_on_exit, true, timeout_ticks);
    }

    microsal::result osal_event_flags_set_isr(microsal::active_traits::event_flags_handle_t* handle,
                                              microsal::event_bits_t                         bits) noexcept
    {
        return osal_event_flags_set(handle, bits);  // tx_event_flags_set is ISR-safe
    }

    // ---------------------------------------------------------------------------
    // Wait-set — not supported on ThreadX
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
#include "../common/emulated_task_notify.inl"

}  // extern "C"
