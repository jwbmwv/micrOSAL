// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file bare_metal_backend.cpp
/// @brief Bare-metal / no-RTOS implementation of all OSAL C-linkage functions
/// @details Provides a minimal cooperative multitasking layer with:
///          - Critical sections via user-supplied macros or ARM PRIMASK
///          - Spin-based mutex using atomic test-and-set
///          - Counting semaphore using atomic counter
///          - Circular-buffer queue protected by critical sections
///          - Software timer driven by a user-supplied `SysTick` handler
///          - Event flags using atomic bit operations
///          - Hosted test-only cooperative tasks with caller-owned ucontext stacks
///          - Production stackful task creation is unsupported without platform context support
///          - No wait_set
///
/// @par Critical section macros (override before including this file):
/// @code
///   #define OSAL_BM_ENTER_CRITICAL()  __disable_irq()
///   #define OSAL_BM_EXIT_CRITICAL()   __enable_irq()
/// @endcode
/// If not defined, the backend falls back to C11 _Noreturn-safe busy waits
/// (safe on single-core systems without real interrupts).
///
/// @par IRQ-mask guard hooks (preferred for microsal::irq_mask_guard):
/// @code
///   #define OSAL_BM_IRQ_STATE_T       unsigned int
///   #define OSAL_BM_IRQ_LOCK()        my_irq_save()
///   #define OSAL_BM_IRQ_UNLOCK(state) my_irq_restore(state)
/// @endcode
/// When these hooks are omitted, the out-of-line implementation uses a hosted
/// no-op token for OSAL_BM_TEST_SELF_TICK builds and PRIMASK save/restore on
/// Cortex-M targets.
///
/// @par SysTick integration:
/// The user's SysTick_Handler (or equivalent) MUST call:
/// @code
///   extern "C" void osal_baremetal_tick();
/// @endcode
/// once per tick period.
///
#ifndef OSAL_BACKEND_BAREMETAL
#define OSAL_BACKEND_BAREMETAL
#endif
#ifndef OSAL_BAREMETAL_MAX_TASKS
#define OSAL_BAREMETAL_MAX_TASKS 8
#endif
#include <microsal/microsal.hpp>
#include <microsal/irq_mask_guard.hpp>

#include <cstring>
#include <cassert>
#include <cstdint>
#include <atomic>
#if defined(OSAL_BM_TEST_SELF_TICK)
#include <cstdlib>
#include <ucontext.h>
#endif

// ---------------------------------------------------------------------------
// Critical section — user may override
// ---------------------------------------------------------------------------
#if !defined(OSAL_BM_ENTER_CRITICAL)
#if defined(__ARM_ARCH_PROFILE) && (__ARM_ARCH_PROFILE == 'M')
namespace
{
std::uint32_t bm_critical_depth = 0U;
std::uint32_t bm_saved_primask  = 0U;

inline void bm_enter_critical() noexcept
{
    if (bm_critical_depth == 0U)
    {
        __asm volatile("mrs %0, primask\n\t"
                       "cpsid i"
                       : "=r"(bm_saved_primask)
                       :
                       : "memory");
    }
    ++bm_critical_depth;
}

inline void bm_exit_critical() noexcept
{
    if (bm_critical_depth == 0U)
    {
        return;
    }
    --bm_critical_depth;
    if (bm_critical_depth == 0U)
    {
        __asm volatile("msr primask, %0" : : "r"(bm_saved_primask) : "memory");
    }
}
}  // namespace

#define OSAL_BM_ENTER_CRITICAL() bm_enter_critical()
#define OSAL_BM_EXIT_CRITICAL() bm_exit_critical()
#else
// No-op fallback for hosted/simulation builds.
#define OSAL_BM_ENTER_CRITICAL() \
    do                           \
    {                            \
    } while (false)
#define OSAL_BM_EXIT_CRITICAL() \
    do                          \
    {                           \
    } while (false)
#endif
#endif

// ---------------------------------------------------------------------------
// Tick counter shared with the SysTick ISR.
// ---------------------------------------------------------------------------
namespace
{
struct bm_pool_guard
{
    bm_pool_guard() noexcept { OSAL_BM_ENTER_CRITICAL(); }
    ~bm_pool_guard() noexcept { OSAL_BM_EXIT_CRITICAL(); }
    bm_pool_guard(const bm_pool_guard&)            = delete;
    bm_pool_guard& operator=(const bm_pool_guard&) = delete;
    bm_pool_guard(bm_pool_guard&&)                 = delete;
    bm_pool_guard& operator=(bm_pool_guard&&)      = delete;
};

#if defined(__ARM_ARCH_PROFILE) && (__ARM_ARCH_PROFILE == 'M') && !defined(OSAL_BM_TEST_SELF_TICK)
// Single-core Cortex-M lacks native 64-bit atomics. Mask the tick interrupt
// across both words and restore the previous mask, including in ISR context.
volatile std::uint64_t g_ticks{0U};

inline std::uint64_t bm_ticks_now() noexcept
{
    const microsal::irq_mask_guard guard{};
    return g_ticks;
}

inline std::uint64_t bm_ticks_advance_one() noexcept
{
    const microsal::irq_mask_guard guard{};
    const auto                     next = g_ticks + 1U;
    g_ticks                             = next;
    return next;
}
#else
std::atomic<std::uint64_t> g_ticks{0U};

inline std::uint64_t bm_ticks_now() noexcept
{
    return g_ticks.load(std::memory_order_relaxed);
}

inline std::uint64_t bm_ticks_advance_one() noexcept
{
    return g_ticks.fetch_add(1U, std::memory_order_relaxed) + 1U;
}

#endif

inline std::uint64_t bm_wait_start(microsal::tick_t timeout) noexcept
{
    return timeout == microsal::NO_WAIT || timeout == microsal::WAIT_FOREVER ? 0U : bm_ticks_now();
}

inline bool bm_wait_expired(std::uint64_t start, microsal::tick_t timeout) noexcept
{
    return timeout == microsal::NO_WAIT || (timeout != microsal::WAIT_FOREVER && bm_ticks_now() - start >= timeout);
}

#if defined(OSAL_BM_TEST_SELF_TICK)
void bm_advance_timers() noexcept;
bool bm_self_tick_active = false;

inline void bm_maybe_self_tick() noexcept
{
    if (bm_self_tick_active)
    {
        return;
    }

    bm_self_tick_active = true;
    (void)bm_ticks_advance_one();
    bm_advance_timers();
    bm_self_tick_active = false;
}
#else
inline void bm_maybe_self_tick() noexcept {}
#endif
}  // namespace

/// @brief Advance the bare-metal tick counter by one tick.
/// @details Call from the target timer interrupt flow on every tick.
/// @note Does not advance software timers. Use @ref osal_baremetal_tick_with_timers
///       when software timer support is required.
extern "C" void osal_baremetal_tick() noexcept
{
    (void)bm_ticks_advance_one();
}

// ---------------------------------------------------------------------------
// Clock
// ---------------------------------------------------------------------------

extern "C"
{
    std::int64_t osal_clock_monotonic_ms() noexcept
    {
        return static_cast<std::int64_t>(bm_ticks_now());
    }

    std::int64_t osal_clock_system_ms() noexcept
    {
        return osal_clock_monotonic_ms();
    }

    microsal::tick_t osal_clock_ticks() noexcept
    {
        return static_cast<microsal::tick_t>(bm_ticks_now());
    }

    std::uint32_t osal_clock_tick_period_us() noexcept
    {
        return 1'000U;  // Default: 1 ms tick.  Override OSAL_BAREMETAL_TICK_PERIOD_US if different.
    }

    // ---------------------------------------------------------------------------
    // Thread — hosted cooperative tasks; no portable production stack switching
    // ---------------------------------------------------------------------------
    /// @note Bare-metal "threads" are cooperative: thread_yield() switches to the
    ///       next ready task.  There is no pre-emption.

#define OSAL_BM_MAX_TASKS OSAL_BAREMETAL_MAX_TASKS
#define OSAL_BM_STACK_GUARD 0xDEADBEEFU

    // bm_task::flags bit positions
    static constexpr std::uint8_t BM_TASK_VALID    = 0x01U;  ///< Slot is in use
    static constexpr std::uint8_t BM_TASK_STARTED  = 0x02U;  ///< Entry has been called at least once
    static constexpr std::uint8_t BM_TASK_FINISHED = 0x04U;  ///< Entry function has returned
    static constexpr std::uint8_t BM_TASK_DETACHED = 0x08U;  ///< Detached; auto-free on finish
    static constexpr std::uint8_t BM_TASK_WAITING  = 0x10U;  ///< Blocked in bm_wait_yield

    struct bm_task
    {
#if defined(OSAL_BM_TEST_SELF_TICK)
        ucontext_t ctx;
#endif
        std::uint8_t flags;  ///< BM_TASK_* bitmask — replaces five separate bool fields
        void (*entry)(void*);
        void*         arg;
        std::uint8_t* stack;
        std::size_t   stack_bytes;
    };

    namespace
    {
    bm_task bm_tasks[OSAL_BM_MAX_TASKS];
    int     bm_current = -1;  ///< Index of currently running task; -1 = caller/scheduler context.
#if defined(OSAL_BM_TEST_SELF_TICK)
    int        bm_last_scheduled  = -1;
    bool       bm_sched_ctx_valid = false;
    ucontext_t bm_sched_ctx;  ///< Caller context returned to when no peer task can run.
    int        bm_find_next_ready_task(int current, bool include_waiting) noexcept
    {
        const int anchor = (current < 0) ? bm_last_scheduled : current;
        const int start  = (anchor < 0) ? 0 : ((anchor + 1) % OSAL_BM_MAX_TASKS);
        for (int i = 0; i < OSAL_BM_MAX_TASKS; ++i)
        {
            const int idx = (start + i) % OSAL_BM_MAX_TASKS;
            if (idx == current)
            {
                continue;
            }
            if ((bm_tasks[idx].flags & BM_TASK_VALID) != 0U && (bm_tasks[idx].flags & BM_TASK_FINISHED) == 0U &&
                (include_waiting || (bm_tasks[idx].flags & BM_TASK_WAITING) == 0U))
            {
                return idx;
            }
        }
        return -1;
    }

    void bm_task_trampoline(int idx) noexcept
    {
        bm_current = idx;
        bm_tasks[idx].entry(bm_tasks[idx].arg);
        bm_tasks[idx].flags |= BM_TASK_FINISHED;
        bm_tasks[idx].flags &= static_cast<std::uint8_t>(~BM_TASK_WAITING);
        if ((bm_tasks[idx].flags & BM_TASK_DETACHED) != 0U)
        {
            bm_tasks[idx].flags &= static_cast<std::uint8_t>(~BM_TASK_VALID);
        }

        const int next = bm_find_next_ready_task(idx, false);
        if (next >= 0)
        {
            bm_last_scheduled = next;
            bm_current        = next;
            setcontext(&bm_tasks[next].ctx);
        }

        bm_current = -1;
        if (bm_sched_ctx_valid)
        {
            setcontext(&bm_sched_ctx);
        }

        std::abort();
    }

    void bm_schedule() noexcept
    {
        if (bm_current < 0)
        {
            const int next = bm_find_next_ready_task(-1, true);
            if (next < 0)
            {
                return;
            }

            bm_last_scheduled = next;
            bm_current        = next;
            swapcontext(&bm_sched_ctx, &bm_tasks[next].ctx);
            bm_current = -1;
            return;
        }

        const int previous = bm_current;
        const int next     = bm_find_next_ready_task(previous, false);
        if (next >= 0)
        {
            bm_last_scheduled = next;
            bm_current        = next;
            swapcontext(&bm_tasks[previous].ctx, &bm_tasks[next].ctx);
            bm_current = previous;
            return;
        }

        if (bm_sched_ctx_valid)
        {
            bm_current = -1;
            swapcontext(&bm_tasks[previous].ctx, &bm_sched_ctx);
            bm_current = previous;
        }
    }
#endif
    }  // namespace

    microsal::result osal_thread_create(microsal::active_traits::thread_handle_t* handle, void (*entry)(void*),
                                        void* arg, microsal::priority_t /*priority*/, microsal::affinity_t /*affinity*/,
                                        void* stack, microsal::stack_size_t stack_bytes, const char* /*name*/) noexcept
    {
        assert(handle != nullptr && entry != nullptr);
#if !defined(OSAL_BM_TEST_SELF_TICK)
        (void)arg;
        (void)stack;
        (void)stack_bytes;
        handle->native = nullptr;
        // setjmp cannot resume an unwound shared stack. No production context port is provided.
        return microsal::error_code::not_supported;
#else
        const bm_pool_guard guard;
        for (auto& task : bm_tasks)
        {
            if ((task.flags & BM_TASK_VALID) == 0U)
            {
                task             = {};
                task.flags       = BM_TASK_VALID;  // started/finished/detached/waiting all clear
                task.entry       = entry;
                task.arg         = arg;
                task.stack       = static_cast<std::uint8_t*>(stack);
                task.stack_bytes = stack_bytes;
#if defined(OSAL_BM_TEST_SELF_TICK)
                getcontext(&task.ctx);
                task.ctx.uc_stack.ss_sp   = task.stack;
                task.ctx.uc_stack.ss_size = task.stack_bytes;
                task.ctx.uc_link          = nullptr;
                // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
                makecontext(&task.ctx, reinterpret_cast<void (*)()>(bm_task_trampoline), 1,
                            static_cast<int>(&task - bm_tasks));
                task.flags |= BM_TASK_STARTED;
#endif
                handle->native = static_cast<void*>(&task);
                return microsal::ok();
            }
        }
        return microsal::error_code::out_of_resources;
#endif
    }

    static bool worker_is_current(microsal::active_traits::thread_handle_t* h) noexcept
    {
        return bm_current >= 0 && h->native == &bm_tasks[bm_current];
    }

    microsal::result osal_thread_join(microsal::active_traits::thread_handle_t* handle,
                                      microsal::tick_t                          timeout) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        if (worker_is_current(handle))
        {
            return microsal::error_code::not_supported;
        }
        auto*      t     = static_cast<bm_task*>(handle->native);
        const auto start = bm_wait_start(timeout);
        while ((t->flags & BM_TASK_FINISHED) == 0U)
        {
            osal_thread_yield();
            if (bm_wait_expired(start, timeout))
            {
                return microsal::error_code::timeout;
            }
        }
        t->flags &= static_cast<std::uint8_t>(~BM_TASK_VALID);
        handle->native = nullptr;
        return microsal::ok();
    }

    microsal::result osal_thread_detach(microsal::active_traits::thread_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        static_cast<bm_task*>(handle->native)->flags |= BM_TASK_DETACHED;
        handle->native = nullptr;
        return microsal::ok();
    }

    microsal::result osal_thread_set_priority(microsal::active_traits::thread_handle_t*, microsal::priority_t) noexcept
    {
        return microsal::error_code::not_supported;
    }

    microsal::result osal_thread_set_affinity(microsal::active_traits::thread_handle_t*, microsal::affinity_t) noexcept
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
        bm_maybe_self_tick();

#if defined(OSAL_BM_TEST_SELF_TICK)
        if (bm_current < 0)
        {
            const bool previous_sched_ctx_valid = bm_sched_ctx_valid;
            bm_sched_ctx_valid                  = true;
            bm_schedule();
            bm_sched_ctx_valid = previous_sched_ctx_valid;
            return;
        }

        bm_schedule();
#endif
    }

    int osal_baremetal_current_task_index() noexcept
    {
        return bm_current;
    }

    namespace
    {
    inline void bm_wait_yield() noexcept
    {
#if defined(OSAL_BM_TEST_SELF_TICK)
        if (bm_current >= 0)
        {
            bm_tasks[bm_current].flags |= BM_TASK_WAITING;
        }
#endif
        osal_thread_yield();
#if defined(OSAL_BM_TEST_SELF_TICK)
        if (bm_current >= 0)
        {
            bm_tasks[bm_current].flags &= static_cast<std::uint8_t>(~BM_TASK_WAITING);
        }
#endif
    }
    }  // namespace

    void osal_thread_sleep_ms(std::uint32_t ms) noexcept
    {
        const std::uint64_t wake = bm_ticks_now() + static_cast<std::uint64_t>(ms);
        while (bm_ticks_now() < wake)
        {
            bm_wait_yield();
        }
    }

    // ---------------------------------------------------------------------------
    // Mutex — spin lock using std::atomic_flag
    // ---------------------------------------------------------------------------

#ifndef OSAL_BM_MAX_MUTEXES
#define OSAL_BM_MAX_MUTEXES 8
#endif
    struct bm_mutex
    {
        std::atomic_flag flag;
    };
    namespace
    {
    bm_mutex bm_mutex_pool[OSAL_BM_MAX_MUTEXES];
    /// Bit-per-slot occupancy map — 1 byte per 8 slots (7× smaller than bool[]).
    std::uint8_t bm_mutex_used_bits[(OSAL_BM_MAX_MUTEXES + 7U) / 8U] = {};
    }  // namespace

    microsal::result osal_mutex_create(microsal::active_traits::mutex_handle_t* handle, bool /*recursive*/) noexcept
    {
        const bm_pool_guard guard;
        for (int i = 0; i < OSAL_BM_MAX_MUTEXES; ++i)
        {
            if ((bm_mutex_used_bits[i / 8] & static_cast<std::uint8_t>(1U << (i % 8))) == 0U)
            {
                bm_mutex_used_bits[i / 8] |= static_cast<std::uint8_t>(1U << (i % 8));
                bm_mutex_pool[i].flag.clear();
                handle->native = static_cast<void*>(&bm_mutex_pool[i]);
                return microsal::ok();
            }
        }
        return microsal::error_code::out_of_resources;
    }

    microsal::result osal_mutex_destroy(microsal::active_traits::mutex_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        const bm_pool_guard guard;
        for (int i = 0; i < OSAL_BM_MAX_MUTEXES; ++i)
        {
            if (&bm_mutex_pool[i] == handle->native)
            {
                bm_mutex_used_bits[i / 8] &= static_cast<std::uint8_t>(~(1U << (i % 8)));
                break;
            }
        }
        handle->native = nullptr;
        return microsal::ok();
    }

    microsal::result osal_mutex_lock(microsal::active_traits::mutex_handle_t* handle, microsal::tick_t timeout) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto*      m     = static_cast<bm_mutex*>(handle->native);
        const auto start = bm_wait_start(timeout);
        while (m->flag.test_and_set(std::memory_order_acquire))
        {
            if (bm_wait_expired(start, timeout))
            {
                return timeout == microsal::NO_WAIT ? microsal::error_code::would_block : microsal::error_code::timeout;
            }
            bm_wait_yield();
        }
        return microsal::ok();
    }

    microsal::result osal_mutex_try_lock(microsal::active_traits::mutex_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto* m = static_cast<bm_mutex*>(handle->native);
        return m->flag.test_and_set(std::memory_order_acquire) ? microsal::error_code::would_block : microsal::ok();
    }

    microsal::result osal_mutex_unlock(microsal::active_traits::mutex_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        static_cast<bm_mutex*>(handle->native)->flag.clear(std::memory_order_release);
        return microsal::ok();
    }

    // ---------------------------------------------------------------------------
    // Semaphore — atomic counter
    // ---------------------------------------------------------------------------

#ifndef OSAL_BM_MAX_SEMS
#define OSAL_BM_MAX_SEMS 8
#endif
    struct bm_semaphore
    {
        std::atomic<unsigned> count;
        unsigned              max;
    };
    namespace
    {
    bm_semaphore bm_sem_pool[OSAL_BM_MAX_SEMS];
    std::uint8_t bm_sem_used_bits[(OSAL_BM_MAX_SEMS + 7U) / 8U] = {};  ///< Bit-per-slot occupancy
    }  // namespace

    microsal::result osal_semaphore_create(microsal::active_traits::semaphore_handle_t* handle, unsigned init,
                                           unsigned max) noexcept
    {
        if (handle == nullptr || max == 0U || init > max)
        {
            return microsal::error_code::invalid_argument;
        }
        const bm_pool_guard guard;
        for (int i = 0; i < OSAL_BM_MAX_SEMS; ++i)
        {
            if ((bm_sem_used_bits[i / 8] & static_cast<std::uint8_t>(1U << (i % 8))) == 0U)
            {
                bm_sem_used_bits[i / 8] |= static_cast<std::uint8_t>(1U << (i % 8));
                bm_sem_pool[i].count.store(init, std::memory_order_relaxed);
                bm_sem_pool[i].max = max;
                handle->native     = static_cast<void*>(&bm_sem_pool[i]);
                return microsal::ok();
            }
        }
        return microsal::error_code::out_of_resources;
    }

    microsal::result osal_semaphore_destroy(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        const bm_pool_guard guard;
        for (int i = 0; i < OSAL_BM_MAX_SEMS; ++i)
        {
            if (&bm_sem_pool[i] == handle->native)
            {
                bm_sem_used_bits[i / 8] &= static_cast<std::uint8_t>(~(1U << (i % 8)));
                break;
            }
        }
        handle->native = nullptr;
        return microsal::ok();
    }

    microsal::result osal_semaphore_give(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto*    semaphore = static_cast<bm_semaphore*>(handle->native);
        unsigned count     = semaphore->count.load(std::memory_order_relaxed);
        while (count < semaphore->max)
        {
            if (semaphore->count.compare_exchange_weak(count, count + 1U, std::memory_order_release,
                                                       std::memory_order_relaxed))
            {
                return microsal::ok();
            }
        }
        return microsal::error_code::overflow;
    }

    microsal::result osal_semaphore_give_isr(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        return osal_semaphore_give(handle);
    }

    microsal::result osal_semaphore_take(microsal::active_traits::semaphore_handle_t* handle,
                                         microsal::tick_t                             timeout) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto*      s     = static_cast<bm_semaphore*>(handle->native);
        const auto start = bm_wait_start(timeout);
        while (true)
        {
            unsigned c = s->count.load(std::memory_order_acquire);
            if (c > 0U)
            {
                if (s->count.compare_exchange_weak(c, c - 1U, std::memory_order_acquire))
                {
                    return microsal::ok();
                }
            }
            else
            {
                if (timeout == microsal::NO_WAIT)
                {
                    return microsal::error_code::would_block;
                }
                if (bm_wait_expired(start, timeout))
                {
                    return microsal::error_code::timeout;
                }
                bm_wait_yield();
            }
        }
    }

    microsal::result osal_semaphore_try_take(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        return osal_semaphore_take(handle, microsal::NO_WAIT);
    }

    // ---------------------------------------------------------------------------
    // Queue — static circular buffer with critical-section protection
    // ---------------------------------------------------------------------------

#ifndef OSAL_BM_MAX_QUEUES
#define OSAL_BM_MAX_QUEUES 4
#endif
    struct bm_queue
    {
        std::uint8_t* buf;
        std::size_t   item_size, capacity, head, tail, count;
    };
    namespace
    {
    bm_queue     bm_queue_pool[OSAL_BM_MAX_QUEUES];
    std::uint8_t bm_queue_used_bits[(OSAL_BM_MAX_QUEUES + 7U) / 8U] = {};  ///< Bit-per-slot occupancy
    }  // namespace

    microsal::result osal_queue_create(microsal::active_traits::queue_handle_t* handle, void* buf,
                                       std::size_t item_size, std::size_t capacity) noexcept
    {
        const bm_pool_guard guard;
        for (int i = 0; i < OSAL_BM_MAX_QUEUES; ++i)
        {
            if ((bm_queue_used_bits[i / 8] & static_cast<std::uint8_t>(1U << (i % 8))) == 0U)
            {
                bm_queue_used_bits[i / 8] |= static_cast<std::uint8_t>(1U << (i % 8));
                bm_queue_pool[i] = {static_cast<std::uint8_t*>(buf), item_size, capacity, 0, 0, 0};
                handle->native   = static_cast<void*>(&bm_queue_pool[i]);
                return microsal::ok();
            }
        }
        return microsal::error_code::out_of_resources;
    }

    microsal::result osal_queue_destroy(microsal::active_traits::queue_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        const bm_pool_guard guard;
        for (int i = 0; i < OSAL_BM_MAX_QUEUES; ++i)
        {
            if (&bm_queue_pool[i] == handle->native)
            {
                bm_queue_used_bits[i / 8] &= static_cast<std::uint8_t>(~(1U << (i % 8)));
                break;
            }
        }
        handle->native = nullptr;
        return microsal::ok();
    }

    microsal::result osal_queue_send(microsal::active_traits::queue_handle_t* handle, const void* item,
                                     microsal::tick_t timeout) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto*      q     = static_cast<bm_queue*>(handle->native);
        const auto start = bm_wait_start(timeout);
        while (true)
        {
            OSAL_BM_ENTER_CRITICAL();
            if (q->count < q->capacity)
            {
                std::memcpy(q->buf + q->tail * q->item_size, item, q->item_size);
                q->tail = (q->tail + 1U) % q->capacity;
                q->count++;
                OSAL_BM_EXIT_CRITICAL();
                return microsal::ok();
            }
            OSAL_BM_EXIT_CRITICAL();
            if (bm_wait_expired(start, timeout))
            {
                return timeout == microsal::NO_WAIT ? microsal::error_code::would_block : microsal::error_code::timeout;
            }
            bm_wait_yield();
        }
    }

    microsal::result osal_queue_send_isr(microsal::active_traits::queue_handle_t* handle, const void* item) noexcept
    {
        return osal_queue_send(handle, item, microsal::NO_WAIT);
    }

    microsal::result osal_queue_receive(microsal::active_traits::queue_handle_t* handle, void* item,
                                        microsal::tick_t timeout) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto*      q     = static_cast<bm_queue*>(handle->native);
        const auto start = bm_wait_start(timeout);
        while (true)
        {
            OSAL_BM_ENTER_CRITICAL();
            if (q->count > 0U)
            {
                std::memcpy(item, q->buf + q->head * q->item_size, q->item_size);
                q->head = (q->head + 1U) % q->capacity;
                q->count--;
                OSAL_BM_EXIT_CRITICAL();
                return microsal::ok();
            }
            OSAL_BM_EXIT_CRITICAL();
            if (bm_wait_expired(start, timeout))
            {
                return timeout == microsal::NO_WAIT ? microsal::error_code::would_block : microsal::error_code::timeout;
            }
            bm_wait_yield();
        }
    }

    microsal::result osal_queue_receive_isr(microsal::active_traits::queue_handle_t* handle, void* item) noexcept
    {
        return osal_queue_receive(handle, item, microsal::NO_WAIT);
    }

    microsal::result osal_queue_peek(microsal::active_traits::queue_handle_t* handle, void* item,
                                     microsal::tick_t) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto* q = static_cast<bm_queue*>(handle->native);
        OSAL_BM_ENTER_CRITICAL();
        if (q->count == 0)
        {
            OSAL_BM_EXIT_CRITICAL();
            return microsal::error_code::would_block;
        }
        std::memcpy(item, q->buf + q->head * q->item_size, q->item_size);
        OSAL_BM_EXIT_CRITICAL();
        return microsal::ok();
    }

    std::size_t osal_queue_count(const microsal::active_traits::queue_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return 0U;
        }
        return static_cast<const bm_queue*>(handle->native)->count;
    }

    std::size_t osal_queue_free(const microsal::active_traits::queue_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return 0U;
        }
        const auto* q = static_cast<const bm_queue*>(handle->native);
        return q->capacity - q->count;
    }

    // ---------------------------------------------------------------------------
    // Timer — software timers polled from osal_baremetal_tick()
    // ---------------------------------------------------------------------------

#ifndef OSAL_BM_MAX_TIMERS
#define OSAL_BM_MAX_TIMERS 8
#endif
    struct bm_timer
    {
        osal_timer_callback_t fn;
        void*                 arg;
        std::uint64_t         deadline;  ///< Absolute tick of next expiry (before period to avoid padding)
        microsal::tick_t      period;    ///< Reload value in ticks
        bool                  auto_reload;
        bool                  active;
        bool                  valid;
    };
    namespace
    {
    bm_timer bm_timer_pool[OSAL_BM_MAX_TIMERS];
    }  // namespace

    // Advance timers — called from osal_baremetal_tick().
}  // close extern "C" temporarily to define the timer advance function

namespace
{
void bm_advance_timers() noexcept
{
    for (auto& t : bm_timer_pool)
    {
        if (!t.valid || !t.active)
        {
            continue;
        }
        if (bm_ticks_now() >= t.deadline)
        {
            if (t.fn != nullptr)
            {
                t.fn(t.arg);
            }
            if (t.auto_reload)
            {
                t.deadline = bm_ticks_now() + static_cast<std::uint64_t>(t.period);
            }
            else
            {
                t.active = false;
            }
        }
    }
}
}  // namespace

extern "C"
{
    // Re-open and add timer advance to tick callback (patch the symbol).
    // Because osal_baremetal_tick() is already defined above, we expose an
    // extended tick that the user can call if they want timer support.
    /// @brief Advance one tick and process software timer expirations.
    /// @details Use this entrypoint from the target timer interrupt flow when
    ///          software timer support is required, instead of
    ///          @ref osal_baremetal_tick.
    void osal_baremetal_tick_with_timers() noexcept
    {
        (void)bm_ticks_advance_one();
        bm_advance_timers();
    }

    microsal::result osal_timer_create(microsal::active_traits::timer_handle_t* handle, const char* /*name*/,
                                       osal_timer_callback_t cb, void* arg, microsal::tick_t period,
                                       bool auto_reload) noexcept
    {
        assert(handle != nullptr && cb != nullptr);
        const bm_pool_guard guard;
        for (auto& timer : bm_timer_pool)
        {
            if (!timer.valid)
            {
                timer          = {cb, arg, 0, period, auto_reload, false, true};
                handle->native = static_cast<void*>(&timer);
                return microsal::ok();
            }
        }
        return microsal::error_code::out_of_resources;
    }

    microsal::result osal_timer_destroy(microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        const bm_pool_guard guard;
        static_cast<bm_timer*>(handle->native)->valid = false;
        handle->native                                = nullptr;
        return microsal::ok();
    }

    microsal::result osal_timer_start(microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto* t     = static_cast<bm_timer*>(handle->native);
        t->deadline = bm_ticks_now() + static_cast<std::uint64_t>(t->period);
        t->active   = true;
        return microsal::ok();
    }

    microsal::result osal_timer_stop(microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        static_cast<bm_timer*>(handle->native)->active = false;
        return microsal::ok();
    }

    microsal::result osal_timer_reset(microsal::active_traits::timer_handle_t* handle) noexcept
    {
        osal_timer_stop(handle);
        return osal_timer_start(handle);
    }

    microsal::result osal_timer_set_period(microsal::active_traits::timer_handle_t* handle, microsal::tick_t p) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto* t     = static_cast<bm_timer*>(handle->native);
        t->period   = p;
        t->deadline = bm_ticks_now() + static_cast<std::uint64_t>(p);
        return microsal::ok();
    }

    bool osal_timer_is_active(const microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return false;
        }
        return static_cast<const bm_timer*>(handle->native)->active;
    }

    // ---------------------------------------------------------------------------
    // Event flags (emulated — shared OSAL mutex + per-waiter semaphores)
    // ---------------------------------------------------------------------------
#include "../common/emulated_event_flags.inl"

    // ---------------------------------------------------------------------------
    // Wait-set — not supported on bare-metal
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

    std::uintptr_t osal_irq_mask() noexcept
    {
#if defined(OSAL_BM_IRQ_LOCK)
        return static_cast<std::uintptr_t>(OSAL_BM_IRQ_LOCK());
#elif defined(OSAL_BM_TEST_SELF_TICK)
        return 0U;
#elif defined(__ARM_ARCH_PROFILE) && (__ARM_ARCH_PROFILE == 'M')
        std::uintptr_t state{};
        __asm volatile("mrs %0, primask\n\t"
                       "cpsid i"
                       : "=r"(state)
                       :
                       : "memory");
        return state;
#else
        return 0U;
#endif
    }

    void osal_irq_restore(std::uintptr_t state) noexcept
    {
#if defined(OSAL_BM_IRQ_UNLOCK)
#if defined(OSAL_BM_IRQ_STATE_T)
        static_assert(sizeof(OSAL_BM_IRQ_STATE_T) <= sizeof(state),
                      "OSAL_BM_IRQ_STATE_T must fit in std::uintptr_t for the out-of-line IRQ guard.");
        OSAL_BM_IRQ_UNLOCK(static_cast<OSAL_BM_IRQ_STATE_T>(state));
#else
        OSAL_BM_IRQ_UNLOCK(state);
#endif
#elif defined(OSAL_BM_TEST_SELF_TICK)
        (void)state;
#elif defined(__ARM_ARCH_PROFILE) && (__ARM_ARCH_PROFILE == 'M')
        __asm volatile("msr primask, %0" : : "r"(state) : "memory");
#else
        (void)state;
#endif
    }

}  // extern "C"
