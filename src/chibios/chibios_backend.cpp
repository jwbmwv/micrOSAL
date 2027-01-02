// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file chibios_backend.cpp
/// @brief ChibiOS/RT implementation of all OSAL C-linkage functions
/// @details Maps every osal_* function to ChibiOS/RT native API:
///          - thread   → chThdCreateStatic / chThdWait / chThdTerminate
///          - mutex    → chMtxInit / chMtxLock / chMtxUnlock (priority inheritance)
///          - semaphore→ chSemInit / chSemWaitTimeout / chSemSignal
///          - queue    → chMBObjectInit / chMBPostTimeout / chMBFetchTimeout (mailbox)
///          - timer    → chVTSet / chVTReset (virtual-timer)
///          - event_flags→ chEvtBroadcastFlags / chEvtWaitAnyTimeout / chEvtWaitAllTimeout
///
///          All kernel objects are held in static pools.
///          Dynamic allocation is never used.
///
///          Includes required: <ch.h> (ChibiOS/RT master header)
///          Build macro:       OSAL_BACKEND_CHIBIOS
///
#ifndef OSAL_BACKEND_CHIBIOS
#define OSAL_BACKEND_CHIBIOS
#endif
#include <microsal/microsal.hpp>

#include "../common/priority_mapping.hpp"
#include "../common/tick_extender.hpp"

#include <ch.h>  ///< ChibiOS/RT header
#include <cassert>
#include <atomic>
#include <cstdint>
#include <cstring>

// ---------------------------------------------------------------------------
// Pool sizes
// ---------------------------------------------------------------------------
#define OSAL_CH_MAX_THREADS 8
#define OSAL_CH_MAX_MUTEXES 16
#define OSAL_CH_MAX_SEMS 16
#define OSAL_CH_MAX_QUEUES 8
#define OSAL_CH_MAX_TIMERS 8
#define OSAL_CH_MAX_FLAGS 8
#ifndef OSAL_CH_MAILBOX_DEPTH
#define OSAL_CH_MAILBOX_DEPTH 16  // maximum queue depth per static slot
#endif

// ---------------------------------------------------------------------------
// Static pools
// ---------------------------------------------------------------------------
namespace
{

mutex_t           ch_mutexes[OSAL_CH_MAX_MUTEXES];
std::atomic<bool> ch_mutex_used[OSAL_CH_MAX_MUTEXES];
semaphore_t       ch_sems[OSAL_CH_MAX_SEMS];
unsigned          ch_sem_max[OSAL_CH_MAX_SEMS];
std::atomic<bool> ch_sem_used[OSAL_CH_MAX_SEMS];

// ChibiOS thread descriptors
struct ch_thread_slot
{
    thread_t*         tp = nullptr;
    std::atomic<bool> used{false};
};
ch_thread_slot ch_threads[OSAL_CH_MAX_THREADS];

// ChibiOS queue slots. Payloads remain in the caller's backing buffer; the
// mailboxes transport free/ready buffer indices rather than payload bytes.
struct ch_mailbox_slot
{
    mailbox_t         ready{};
    mailbox_t         free{};
    msg_t             ready_buffer[OSAL_CH_MAILBOX_DEPTH]{};
    msg_t             free_buffer[OSAL_CH_MAILBOX_DEPTH]{};
    std::uint8_t*     storage   = nullptr;
    std::size_t       item_size = 0U;
    std::size_t       capacity  = 0U;
    std::atomic<bool> used{false};
};
ch_mailbox_slot ch_mailboxes[OSAL_CH_MAX_QUEUES];

// ChibiOS virtual-timer slots
struct ch_vt_slot
{
    virtual_timer_t       vt{};
    osal_timer_callback_t fn          = nullptr;
    void*                 arg         = nullptr;
    sysinterval_t         period      = 0;
    bool                  auto_reload = false;
    std::atomic<bool>     used{false};
    std::atomic<bool>     callback_gate{false};
    std::atomic<bool>     ever_started{false};
    std::atomic<bool>     active{false};
};
ch_vt_slot ch_timers[OSAL_CH_MAX_TIMERS];

// ChibiOS event source slots (for event flags)
struct ch_event_slot
{
    event_source_t    src{};
    eventflags_t      flags = 0U;  // shadow register for get
    std::atomic<bool> used{false};
};
ch_event_slot ch_events[OSAL_CH_MAX_FLAGS];
static_assert(std::atomic<bool>::is_always_lock_free);

struct ch_irq_guard
{
    syssts_t state = chSysGetStatusAndLockX();
    ~ch_irq_guard() { chSysRestoreStatusX(state); }
};

// ---------------------------------------------------------------------------
// Generic pool helpers
// ---------------------------------------------------------------------------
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

template<typename T, std::size_t N>
T* pool_simple_acquire(T (&pool)[N], std::atomic<bool> (&used)[N]) noexcept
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
void pool_simple_release(T (&pool)[N], std::atomic<bool> (&used)[N], T* p) noexcept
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
// Helpers
// ---------------------------------------------------------------------------

constexpr tprio_t osal_to_ch_priority(microsal::priority_t p) noexcept
{
    const tprio_t range = static_cast<tprio_t>(HIGHPRIO - LOWPRIO);
    return LOWPRIO + static_cast<tprio_t>(microsal::detail::osal_priority_to_step(p, static_cast<int>(range)));
}

constexpr sysinterval_t to_ch_ticks(microsal::tick_t t) noexcept
{
    if (t == microsal::WAIT_FOREVER)
    {
        return TIME_INFINITE;
    }
    if (t == microsal::NO_WAIT)
    {
        return TIME_IMMEDIATE;
    }
    return static_cast<sysinterval_t>(
        t);  // NOLINT(bugprone-narrowing-conversions,cppcoreguidelines-narrowing-conversions)
}

// ---------------------------------------------------------------------------
// Timer callback (virtual-timer callback runs in ISR context)
// ---------------------------------------------------------------------------
void ch_vt_callback(virtual_timer_t* vtp, void* arg) noexcept
{
    auto* slot = static_cast<ch_vt_slot*>(arg);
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
        chSysLockFromISR();
        chVTSetI(vtp, slot->period, ch_vt_callback, arg);
        chSysUnlockFromISR();
    }
    slot->callback_gate.store(false, std::memory_order_release);
}

microsal::result ch_event_wait_impl(microsal::active_traits::event_flags_handle_t* handle, microsal::event_bits_t bits,
                                    microsal::event_bits_t* actual, bool clear_on_exit, bool all,
                                    microsal::tick_t timeout) noexcept
{
    if (handle == nullptr || handle->native == nullptr)
    {
        return microsal::error_code::not_initialized;
    }
    if (bits == 0U)
    {
        return microsal::error_code::invalid_argument;
    }
    auto*           slot   = static_cast<ch_event_slot*>(handle->native);
    const auto      target = static_cast<eventflags_t>(bits);
    const systime_t start  = chVTGetSystemTimeX();
    for (;;)
    {
        {
            ch_irq_guard       guard;
            const eventflags_t got = slot->flags & target;
            if (all ? got == target : got != 0U)
            {
                if (actual != nullptr)
                {
                    *actual = static_cast<microsal::event_bits_t>(slot->flags);
                }
                if (clear_on_exit)
                {
                    slot->flags &= ~got;
                }
                return microsal::ok();
            }
        }
        if (timeout == microsal::NO_WAIT)
        {
            return microsal::error_code::would_block;
        }
        if (timeout != microsal::WAIT_FOREVER && static_cast<systime_t>(chVTGetSystemTimeX() - start) >= timeout)
        {
            return microsal::error_code::timeout;
        }
        chThdSleep(1);
    }
}

// chVTGetSystemTimeX() is a systime_t of CH_CFG_ST_RESOLUTION bits that wraps (about 5 days for 32 bits at the
// default 10 kHz, 6.6 s for 16 bits); see tick_extender.hpp for the once-per-half-wrap read requirement.
microsal::detail::tick_extender<systime_t> chibios_clock;

std::uint64_t chibios_extended_ticks() noexcept
{
    return chibios_clock.now([] { return chVTGetSystemTimeX(); });
}

}  // namespace

// RT 7 takes void*; RT 8 takes stkline_t*. Both require the same working-area alignment.
template<typename F>
struct ch_first_param;
template<typename R, typename P0, typename... Ps>
struct ch_first_param<R (*)(P0, Ps...)>
{
    using type = P0;
};
using ch_working_area_ptr = ch_first_param<decltype(&chThdCreateStatic)>::type;

extern "C"
{
    // ---------------------------------------------------------------------------
    // Clock
    // ---------------------------------------------------------------------------

    std::int64_t osal_clock_monotonic_ms() noexcept
    {
        return microsal::detail::ticks_to_ms(chibios_extended_ticks(), CH_CFG_ST_FREQUENCY);
    }

    std::int64_t osal_clock_system_ms() noexcept
    {
        return osal_clock_monotonic_ms();  // no wall clock on ChibiOS
    }

    microsal::tick_t osal_clock_ticks() noexcept
    {
        return static_cast<microsal::tick_t>(chibios_extended_ticks());
    }

    std::uint32_t osal_clock_tick_period_us() noexcept
    {
        return static_cast<std::uint32_t>(1'000'000U / CH_CFG_ST_FREQUENCY);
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
        auto* slot = pool_acquire_by_used(ch_threads);
        if (slot == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }

        // ChibiOS entry signature: THD_FUNCTION(name, arg) => void name(void *arg)
        slot->tp = chThdCreateStatic(static_cast<ch_working_area_ptr>(stack), static_cast<size_t>(stack_bytes),
                                     osal_to_ch_priority(priority), reinterpret_cast<tfunc_t>(entry), arg);
        if (slot->tp == nullptr)
        {
            pool_release_by_used(ch_threads, slot);
            return microsal::error_code::out_of_resources;
        }
#if CH_CFG_USE_REGISTRY == TRUE
        if (name != nullptr)
        {
            slot->tp->name = name;
        }
#endif
        handle->native = static_cast<void*>(slot);
        return microsal::ok();
    }

    static bool worker_is_current(microsal::active_traits::thread_handle_t* h) noexcept
    {
        return chThdGetSelfX() == static_cast<ch_thread_slot*>(h->native)->tp;
    }

    microsal::result osal_thread_join(microsal::active_traits::thread_handle_t* handle,
                                      microsal::tick_t                          timeout) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        if (timeout != microsal::WAIT_FOREVER)
        {
            return microsal::error_code::not_supported;
        }
        if (worker_is_current(handle))
        {
            return microsal::error_code::not_supported;
        }
        auto* slot = static_cast<ch_thread_slot*>(handle->native);
#if CH_CFG_USE_WAITEXIT == TRUE
        chThdWait(slot->tp);
#else
        return microsal::error_code::not_supported;
#endif
        pool_release_by_used(ch_threads, slot);
        handle->native = nullptr;
        return microsal::ok();
    }

    microsal::result osal_thread_detach(microsal::active_traits::thread_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        pool_release_by_used(ch_threads, static_cast<ch_thread_slot*>(handle->native));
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
        auto* slot = static_cast<ch_thread_slot*>(handle->native);
        if (slot->tp != chThdGetSelfX())
        {
            return microsal::error_code::not_supported;
        }
        chThdSetPriority(osal_to_ch_priority(priority));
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
        chThdYield();
    }

    void osal_thread_sleep_ms(std::uint32_t ms) noexcept
    {
        chThdSleepMilliseconds(ms);
    }

    // ---------------------------------------------------------------------------
    // Mutex (built-in priority inheritance)
    // ---------------------------------------------------------------------------

    microsal::result osal_mutex_create(microsal::active_traits::mutex_handle_t* handle, bool /*recursive*/) noexcept
    {
        mutex_t* m = pool_simple_acquire(ch_mutexes, ch_mutex_used);
        if (m == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }
        chMtxObjectInit(m);
        handle->native = static_cast<void*>(m);
        return microsal::ok();
    }

    // ChibiOS has no mutex destructor; the slot is simply marked unused.
    microsal::result osal_mutex_destroy(microsal::active_traits::mutex_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        auto* m = static_cast<mutex_t*>(handle->native);
        pool_simple_release(ch_mutexes, ch_mutex_used, m);
        handle->native = nullptr;
        return microsal::ok();
    }

    // ChibiOS does not provide a timed mutex lock; any finite timeout uses try-lock
    // and returns microsal::error_code::timeout if the lock cannot be taken immediately.
    microsal::result osal_mutex_lock(microsal::active_traits::mutex_handle_t* handle,
                                     microsal::tick_t                         timeout_ticks) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto* m = static_cast<mutex_t*>(handle->native);

        if (timeout_ticks == microsal::WAIT_FOREVER)
        {
            chMtxLock(m);
            return microsal::ok();
        }
        // ChibiOS lacks a portable timed lock. Retry once per tick with a
        // single extended deadline so the native counter can wrap.
        if (timeout_ticks == microsal::NO_WAIT)
        {
            return chMtxTryLock(m) ? microsal::ok() : microsal::error_code::would_block;
        }
        const auto start = chibios_extended_ticks();
        while (!chMtxTryLock(m))
        {
            if (chibios_extended_ticks() - start >= timeout_ticks)
            {
                return microsal::error_code::timeout;
            }
            chThdSleep(1);
        }
        return microsal::ok();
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
        chMtxUnlock(static_cast<mutex_t*>(handle->native));
        return microsal::ok();
    }

    // ---------------------------------------------------------------------------
    // Semaphore (counting semaphore)
    // ---------------------------------------------------------------------------

    microsal::result osal_semaphore_create(microsal::active_traits::semaphore_handle_t* handle, unsigned initial_count,
                                           unsigned max_count) noexcept
    {
        if (handle == nullptr || max_count == 0U || initial_count > max_count ||
            max_count > static_cast<unsigned>(std::numeric_limits<cnt_t>::max()))
        {
            return microsal::error_code::invalid_argument;
        }
        semaphore_t* s = pool_simple_acquire(ch_sems, ch_sem_used);
        if (s == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }
        chSemObjectInit(s, static_cast<cnt_t>(initial_count));
        ch_sem_max[s - ch_sems] = max_count;
        handle->native          = static_cast<void*>(s);
        return microsal::ok();
    }

    microsal::result osal_semaphore_destroy(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        auto* s = static_cast<semaphore_t*>(handle->native);
        chSemReset(s, 0);
        pool_simple_release(ch_sems, ch_sem_used, s);
        handle->native = nullptr;
        return microsal::ok();
    }

    microsal::result osal_semaphore_give(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto* s = static_cast<semaphore_t*>(handle->native);
        chSysLock();
        if (chSemGetCounterI(s) >= static_cast<cnt_t>(ch_sem_max[s - ch_sems]))
        {
            chSysUnlock();
            return microsal::error_code::overflow;
        }
        chSemSignalI(s);
        chSchRescheduleS();
        chSysUnlock();
        return microsal::ok();
    }

    microsal::result osal_semaphore_give_isr(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        chSysLockFromISR();
        auto* s = static_cast<semaphore_t*>(handle->native);
        if (chSemGetCounterI(s) >= static_cast<cnt_t>(ch_sem_max[s - ch_sems]))
        {
            chSysUnlockFromISR();
            return microsal::error_code::overflow;
        }
        chSemSignalI(s);
        chSysUnlockFromISR();
        return microsal::ok();
    }

    microsal::result osal_semaphore_take(microsal::active_traits::semaphore_handle_t* handle,
                                         microsal::tick_t                             timeout_ticks) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        const msg_t r = chSemWaitTimeout(static_cast<semaphore_t*>(handle->native), to_ch_ticks(timeout_ticks));
        if (r == MSG_OK)
        {
            return microsal::ok();
        }
        return r == MSG_TIMEOUT ? (timeout_ticks == microsal::NO_WAIT ? microsal::error_code::would_block
                                                                      : microsal::error_code::timeout)
                                : microsal::error_code::unknown;
    }

    microsal::result osal_semaphore_try_take(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        return osal_semaphore_take(handle, microsal::NO_WAIT);
    }

    // ---------------------------------------------------------------------------
    // Queue (caller storage plus ChibiOS mailbox indices)
    // ---------------------------------------------------------------------------

    // Two native mailboxes transport indices into buffer: one
    // tracks free entries and the other tracks FIFO-ready entries.
    microsal::result osal_queue_create(microsal::active_traits::queue_handle_t* handle, void* buffer,
                                       std::size_t item_size, std::size_t capacity) noexcept
    {
        if (handle == nullptr || buffer == nullptr || item_size == 0U || capacity == 0U)
        {
            return microsal::error_code::invalid_argument;
        }
        if (capacity > OSAL_CH_MAILBOX_DEPTH)
        {
            return microsal::error_code::not_supported;
        }
        auto* slot = pool_acquire_by_used(ch_mailboxes);
        if (slot == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }

        slot->storage   = static_cast<std::uint8_t*>(buffer);
        slot->item_size = item_size;
        slot->capacity  = capacity;
        chMBObjectInit(&slot->ready, slot->ready_buffer, capacity);
        chMBObjectInit(&slot->free, slot->free_buffer, capacity);
        for (std::size_t index = 0U; index < capacity; ++index)
        {
            if (chMBPostTimeout(&slot->free, static_cast<msg_t>(index), TIME_IMMEDIATE) != MSG_OK)
            {
                chMBReset(&slot->ready);
                chMBReset(&slot->free);
                pool_release_by_used(ch_mailboxes, slot);
                return microsal::error_code::out_of_resources;
            }
        }
        handle->native = static_cast<void*>(slot);
        return microsal::ok();
    }

    microsal::result osal_queue_destroy(microsal::active_traits::queue_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        auto* slot = static_cast<ch_mailbox_slot*>(handle->native);
        chMBReset(&slot->ready);
        chMBReset(&slot->free);
        slot->storage   = nullptr;
        slot->item_size = 0U;
        slot->capacity  = 0U;
        pool_release_by_used(ch_mailboxes, slot);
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
        auto*       slot = static_cast<ch_mailbox_slot*>(handle->native);
        msg_t       index_message;
        const msg_t fetch_result = chMBFetchTimeout(&slot->free, &index_message, to_ch_ticks(timeout_ticks));
        if (fetch_result != MSG_OK)
        {
            return fetch_result == MSG_TIMEOUT ? (timeout_ticks == microsal::NO_WAIT ? microsal::error_code::would_block
                                                                                     : microsal::error_code::timeout)
                                               : microsal::error_code::unknown;
        }
        const std::size_t index = static_cast<std::size_t>(index_message);
        if (index >= slot->capacity)
        {
            (void)chMBPostTimeout(&slot->free, index_message, TIME_IMMEDIATE);
            return microsal::error_code::not_initialized;
        }
        std::memcpy(slot->storage + (index * slot->item_size), item, slot->item_size);
        if (chMBPostTimeout(&slot->ready, index_message, TIME_IMMEDIATE) == MSG_OK)
        {
            return microsal::ok();
        }
        (void)chMBPostTimeout(&slot->free, index_message, TIME_IMMEDIATE);
        return microsal::error_code::out_of_resources;
    }

    microsal::result osal_queue_send_isr(microsal::active_traits::queue_handle_t* handle, const void* item) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        if (item == nullptr)
        {
            return microsal::error_code::invalid_argument;
        }
        auto* slot = static_cast<ch_mailbox_slot*>(handle->native);
        msg_t index_message;
        chSysLockFromISR();
        const msg_t fetch_result = chMBFetchI(&slot->free, &index_message);
        if (fetch_result == MSG_OK)
        {
            const std::size_t index = static_cast<std::size_t>(index_message);
            if (index < slot->capacity)
            {
                std::memcpy(slot->storage + (index * slot->item_size), item, slot->item_size);
                if (chMBPostI(&slot->ready, index_message) == MSG_OK)
                {
                    chSysUnlockFromISR();
                    return microsal::ok();
                }
            }
            (void)chMBPostI(&slot->free, index_message);
        }
        chSysUnlockFromISR();
        return microsal::error_code::would_block;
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
        auto*       slot = static_cast<ch_mailbox_slot*>(handle->native);
        msg_t       index_message;
        const msg_t fetch_result = chMBFetchTimeout(&slot->ready, &index_message, to_ch_ticks(timeout_ticks));
        if (fetch_result != MSG_OK)
        {
            return fetch_result == MSG_TIMEOUT ? (timeout_ticks == microsal::NO_WAIT ? microsal::error_code::would_block
                                                                                     : microsal::error_code::timeout)
                                               : microsal::error_code::unknown;
        }
        const std::size_t index = static_cast<std::size_t>(index_message);
        if (index >= slot->capacity)
        {
            return microsal::error_code::not_initialized;
        }
        std::memcpy(item, slot->storage + (index * slot->item_size), slot->item_size);
        if (chMBPostTimeout(&slot->free, index_message, TIME_IMMEDIATE) == MSG_OK)
        {
            return microsal::ok();
        }
        return microsal::error_code::out_of_resources;
    }

    microsal::result osal_queue_receive_isr(microsal::active_traits::queue_handle_t* handle, void* item) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        if (item == nullptr)
        {
            return microsal::error_code::invalid_argument;
        }
        auto* slot = static_cast<ch_mailbox_slot*>(handle->native);
        msg_t index_message;
        chSysLockFromISR();
        const msg_t fetch_result = chMBFetchI(&slot->ready, &index_message);
        if (fetch_result == MSG_OK)
        {
            const std::size_t index = static_cast<std::size_t>(index_message);
            if (index < slot->capacity)
            {
                std::memcpy(item, slot->storage + (index * slot->item_size), slot->item_size);
                if (chMBPostI(&slot->free, index_message) == MSG_OK)
                {
                    chSysUnlockFromISR();
                    return microsal::ok();
                }
            }
        }
        chSysUnlockFromISR();
        return microsal::error_code::would_block;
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
        const auto* slot = static_cast<const ch_mailbox_slot*>(handle->native);
        chSysLock();
        const std::size_t count = static_cast<std::size_t>(chMBGetUsedCountI(&slot->ready));
        chSysUnlock();
        return count;
    }

    std::size_t osal_queue_free(const microsal::active_traits::queue_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return 0U;
        }
        const auto* slot = static_cast<const ch_mailbox_slot*>(handle->native);
        chSysLock();
        const std::size_t count = static_cast<std::size_t>(chMBGetUsedCountI(&slot->free));
        chSysUnlock();
        return count;
    }

    // ---------------------------------------------------------------------------
    // Timer (virtual timer — callback in ISR context)
    // ---------------------------------------------------------------------------

    // The timer is created but not started; call osal_timer_start() to arm it.
    microsal::result osal_timer_create(microsal::active_traits::timer_handle_t* handle, const char* /*name*/,
                                       osal_timer_callback_t callback, void* arg, microsal::tick_t period_ticks,
                                       bool auto_reload) noexcept
    {
        if (handle == nullptr || callback == nullptr || period_ticks == 0U || period_ticks == microsal::WAIT_FOREVER ||
            period_ticks > std::numeric_limits<sysinterval_t>::max())
        {
            return microsal::error_code::invalid_argument;
        }
        if (handle->native != nullptr)
        {
            return microsal::error_code::already_exists;
        }
        auto* slot = pool_acquire_by_used(ch_timers);
        if (slot == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }
        chVTObjectInit(&slot->vt);
        slot->fn          = callback;
        slot->arg         = arg;
        slot->period      = static_cast<sysinterval_t>(period_ticks);
        slot->auto_reload = auto_reload;
        slot->callback_gate.store(false, std::memory_order_release);
        slot->ever_started.store(false, std::memory_order_relaxed);
        slot->active.store(false, std::memory_order_relaxed);
        handle->native = static_cast<void*>(slot);
        return microsal::ok();
    }

    microsal::result osal_timer_destroy(microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        auto* slot = static_cast<ch_vt_slot*>(handle->native);
        // Reset does not establish a portable barrier for already-dispatched callbacks.
        if (slot->ever_started.load(std::memory_order_acquire))
        {
            return microsal::error_code::not_supported;
        }
        if (slot->callback_gate.exchange(true, std::memory_order_acquire))
        {
            return microsal::error_code::not_supported;
        }
        chVTReset(&slot->vt);
        slot->fn          = nullptr;
        slot->auto_reload = false;
        // Keep the gate closed until a subsequent create initializes this slot.
        pool_release_by_used(ch_timers, slot);
        handle->native = nullptr;
        return microsal::ok();
    }

    microsal::result osal_timer_start(microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto* slot = static_cast<ch_vt_slot*>(handle->native);
        if (slot->ever_started.exchange(true, std::memory_order_acq_rel))
        {
            return microsal::error_code::not_supported;
        }
        slot->active = true;
        chVTSet(&slot->vt, slot->period, ch_vt_callback, slot);
        return microsal::ok();
    }

    microsal::result osal_timer_stop(microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto* slot = static_cast<ch_vt_slot*>(handle->native);
        if (slot->callback_gate.exchange(true, std::memory_order_acquire))
        {
            return microsal::error_code::not_supported;
        }
        slot->active = false;
        chVTReset(&slot->vt);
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
        auto* slot = static_cast<ch_vt_slot*>(handle->native);
        if (slot->active.load(std::memory_order_acquire))
        {
            return microsal::error_code::not_supported;
        }
        if (new_period_ticks == 0U || new_period_ticks == microsal::WAIT_FOREVER ||
            new_period_ticks > std::numeric_limits<sysinterval_t>::max())
        {
            return microsal::error_code::invalid_argument;
        }
        if (slot->callback_gate.exchange(true, std::memory_order_acquire))
        {
            return microsal::error_code::not_supported;
        }
        slot->period = static_cast<sysinterval_t>(new_period_ticks);
        slot->callback_gate.store(false, std::memory_order_release);
        return microsal::ok();
    }

    bool osal_timer_is_active(const microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return false;
        }
        return chVTIsArmed(&static_cast<const ch_vt_slot*>(handle->native)->vt);
    }

    // ---------------------------------------------------------------------------
    // Event flags — ChibiOS event source + listener pattern
    // ---------------------------------------------------------------------------
    // ChibiOS events are based on event sources (broadcast) and event listeners.
    // For simplicity, we use the direct thread event flags approach with a
    // shadow flags register stored per OSAL event object.

    // A shadow flags register is maintained for osal_event_flags_get().
    microsal::result osal_event_flags_create(microsal::active_traits::event_flags_handle_t* handle) noexcept
    {
        auto* slot = pool_acquire_by_used(ch_events);
        if (slot == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }
        chEvtObjectInit(&slot->src);
        slot->flags    = 0U;
        handle->native = static_cast<void*>(slot);
        return microsal::ok();
    }

    microsal::result osal_event_flags_destroy(microsal::active_traits::event_flags_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        auto* slot = static_cast<ch_event_slot*>(handle->native);
        pool_release_by_used(ch_events, slot);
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
        auto*        slot = static_cast<ch_event_slot*>(handle->native);
        ch_irq_guard guard;
        slot->flags |= static_cast<eventflags_t>(bits);
        chEvtBroadcastFlagsI(&slot->src, static_cast<eventflags_t>(bits));
        return microsal::ok();
    }

    // No broadcast is issued for cleared flags; waiting threads are not woken.
    microsal::result osal_event_flags_clear(microsal::active_traits::event_flags_handle_t* handle,
                                            microsal::event_bits_t                         bits) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto*        slot = static_cast<ch_event_slot*>(handle->native);
        ch_irq_guard guard;
        slot->flags &= ~static_cast<eventflags_t>(bits);
        return microsal::ok();
    }

    microsal::event_bits_t osal_event_flags_get(const microsal::active_traits::event_flags_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return 0U;
        }
        ch_irq_guard guard;
        return static_cast<microsal::event_bits_t>(static_cast<const ch_event_slot*>(handle->native)->flags);
    }

    microsal::result osal_event_flags_wait_any(microsal::active_traits::event_flags_handle_t* handle,
                                               microsal::event_bits_t bits, microsal::event_bits_t* actual,
                                               bool clear_on_exit, microsal::tick_t timeout) noexcept
    {
        return ch_event_wait_impl(handle, bits, actual, clear_on_exit, false, timeout);
    }

    microsal::result osal_event_flags_wait_all(microsal::active_traits::event_flags_handle_t* handle,
                                               microsal::event_bits_t bits, microsal::event_bits_t* actual,
                                               bool clear_on_exit, microsal::tick_t timeout) noexcept
    {
        return ch_event_wait_impl(handle, bits, actual, clear_on_exit, true, timeout);
    }

    microsal::result osal_event_flags_set_isr(microsal::active_traits::event_flags_handle_t* handle,
                                              microsal::event_bits_t                         bits) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto* slot = static_cast<ch_event_slot*>(handle->native);
        chSysLockFromISR();
        slot->flags |= static_cast<eventflags_t>(bits);
        chEvtBroadcastFlagsI(&slot->src, static_cast<eventflags_t>(bits));
        chSysUnlockFromISR();
        return microsal::ok();
    }

    // ---------------------------------------------------------------------------
    // Condition variable (native — ChibiOS condition_variable_t)
    // ---------------------------------------------------------------------------

#define OSAL_CH_MAX_CONDVARS 8

    namespace
    {

    struct ch_condvar_slot
    {
        condition_variable_t cv{};
        std::atomic<bool>    used{false};
    };
    ch_condvar_slot ch_condvars[OSAL_CH_MAX_CONDVARS];

    }  // namespace

    microsal::result osal_condvar_create(microsal::active_traits::condvar_handle_t* handle) noexcept
    {
        if (handle == nullptr)
        {
            return microsal::error_code::invalid_argument;
        }
        auto* slot = pool_acquire_by_used(ch_condvars);
        if (slot == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }
        chCondObjectInit(&slot->cv);
        handle->native = static_cast<void*>(slot);
        return microsal::ok();
    }

    microsal::result osal_condvar_destroy(microsal::active_traits::condvar_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        auto* slot = static_cast<ch_condvar_slot*>(handle->native);
        pool_release_by_used(ch_condvars, slot);
        handle->native = nullptr;
        return microsal::ok();
    }

    // ChibiOS implicitly unlocks the top-of-stack mutex during the wait.
    microsal::result osal_condvar_wait(microsal::active_traits::condvar_handle_t* handle,
                                       microsal::active_traits::mutex_handle_t*   mutex,
                                       microsal::tick_t                           timeout) noexcept
    {
        if (handle == nullptr || handle->native == nullptr || mutex == nullptr || mutex->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto* slot = static_cast<ch_condvar_slot*>(handle->native);
        // ChibiOS condvar implicitly unlocks/re-locks the top-of-stack mutex.
        // The caller must have locked the OSAL mutex (via chMtxLock) before calling.
        (void)mutex;
        msg_t r;
        if (timeout == microsal::WAIT_FOREVER)
        {
            r = chCondWait(&slot->cv);
        }
        else
        {
            r = chCondWaitTimeout(&slot->cv, to_ch_ticks(timeout));
        }
        return (r == MSG_OK) ? microsal::ok() : microsal::error_code::timeout;
    }

    microsal::result osal_condvar_notify_one(microsal::active_traits::condvar_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto* slot = static_cast<ch_condvar_slot*>(handle->native);
        chCondSignal(&slot->cv);
        return microsal::ok();
    }

    microsal::result osal_condvar_notify_all(microsal::active_traits::condvar_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto* slot = static_cast<ch_condvar_slot*>(handle->native);
        chCondBroadcast(&slot->cv);
        return microsal::ok();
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
    // Work queue (emulated — OSAL thread + mutex + semaphore + ring buffer)
    // ---------------------------------------------------------------------------

#if CH_CFG_USE_WAITEXIT != TRUE
#define OSAL_WQ_NO_JOIN
#endif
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
