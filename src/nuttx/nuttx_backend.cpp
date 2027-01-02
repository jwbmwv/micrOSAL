// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file nuttx_backend.cpp
/// @brief Apache NuttX RTOS implementation of all OSAL C-linkage functions
/// @details NuttX is POSIX-conformant, but this backend uses NuttX-native APIs
///          where they provide advantages over pure POSIX:
///
///          - nxsem_*   — returns -errno directly (no global errno overhead)
///          - nxmutex_* — proper recursive mutex with priority inheritance
///          - nxmq_*    — native message queues (POSIX mq_* compatible but typed)
///          - work_queue() for deferred timer callbacks on the hi-/lo-priority
///            work queues (avoids spawning a thread per timer like SIGEV_THREAD)
///          - clock_systime_ticks() for direct tick access
///
///          Falls back to POSIX where no native advantage exists (e.g., pthread
///          for threads).
///
///          Includes required: <nuttx/config.h>, <nuttx/semaphore.h>,
///                             <nuttx/mutex.h>, <nuttx/wqueue.h>,
///                             <nuttx/clock.h>
///          Build macro:       OSAL_BACKEND_NUTTX
///
#ifndef OSAL_BACKEND_NUTTX
#define OSAL_BACKEND_NUTTX
#endif
#include <microsal/microsal.hpp>
#include <microsal/detail/atomic_compat.hpp>
#include "../common/backend_timeout_adapter.hpp"
#include "../common/pthread_queue_wait.hpp"
#include "../common/priority_mapping.hpp"
#include "../common/tick_extender.hpp"

#include <nuttx/config.h>
#include <nuttx/semaphore.h>
#include <nuttx/mutex.h>
#include <nuttx/wqueue.h>
#include <nuttx/clock.h>

#include <pthread.h>
#include <mqueue.h>
#include <sched.h>
#include <cstdio>
#include <ctime>
#include <cerrno>
#include <csignal>
#include <cassert>
#include <cstring>
#include <new>

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

namespace
{
struct nx_sem_slot
{
    std::atomic<bool>     used{};
    std::atomic<sem_t*>   id{};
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
static_assert(std::atomic<sem_t*>::is_always_lock_free);
#ifndef OSAL_NX_MAX_SEMS
#define OSAL_NX_MAX_SEMS 64
#endif
nx_sem_slot nx_sems[OSAL_NX_MAX_SEMS];

nx_sem_slot* nx_sem_find(sem_t* id) noexcept
{
    for (auto& slot : nx_sems)
    {
        if (slot.id.load(std::memory_order_acquire) == id)
        {
            return &slot;
        }
    }
    return nullptr;
}

struct timespec ms_to_abs_timespec(microsal::tick_t ms) noexcept
{
    return microsal::detail::backend_timeout_adapter::to_abs_timespec(CLOCK_MONOTONIC, ms);
}

// Select the best clock source for queue condition variables.
#if defined(__APPLE__) || !defined(_POSIX_MONOTONIC_CLOCK)
constexpr clockid_t kQueueCondClock = CLOCK_REALTIME;
#else
constexpr clockid_t kQueueCondClock = CLOCK_MONOTONIC;
#endif

struct timespec ms_to_abs_timespec_cond(microsal::tick_t timeout_ticks) noexcept
{
    return microsal::detail::backend_timeout_adapter::to_abs_timespec(kQueueCondClock, timeout_ticks);
}

int cond_init_monotonic(pthread_cond_t* cond) noexcept
{
#if defined(__APPLE__) || !defined(_POSIX_MONOTONIC_CLOCK)
    return pthread_cond_init(cond, nullptr);
#else
    pthread_condattr_t attr;
    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    const int rc = pthread_cond_init(cond, &attr);
    pthread_condattr_destroy(&attr);
    return rc;
#endif
}

// ---------------------------------------------------------------------------
// Timer context (work-queue based)
// ---------------------------------------------------------------------------
#define OSAL_NX_MAX_TIMERS 16

struct nx_timer_ctx
{
    struct work_s         work;
    osal_timer_callback_t fn           = nullptr;
    void*                 arg          = nullptr;
    uint32_t              period_ticks = 0;
    bool                  auto_reload  = false;
    std::atomic<bool>     active{false};
    std::atomic<bool>     used{false};
    std::atomic<bool>     callback_gate{false};
};
nx_timer_ctx nx_timer_ctxs[OSAL_NX_MAX_TIMERS];

void nx_timer_worker(void* arg) noexcept
{
    auto* ctx = static_cast<nx_timer_ctx*>(arg);
    if (ctx->callback_gate.exchange(true, std::memory_order_acquire))
    {
        return;
    }
    if (!ctx->active.load(std::memory_order_acquire))
    {
        ctx->callback_gate.store(false, std::memory_order_release);
        return;
    }
    if (ctx->fn != nullptr)
    {
        if (!ctx->auto_reload)
        {
            ctx->active.store(false, std::memory_order_release);
        }
        ctx->fn(ctx->arg);
    }
    if (ctx->auto_reload && ctx->active)
    {
        if (work_queue(LPWORK, &ctx->work, nx_timer_worker, ctx, ctx->period_ticks) < 0)
        {
            ctx->active.store(false, std::memory_order_release);
        }
    }
    ctx->callback_gate.store(false, std::memory_order_release);
}

/// OSAL priorities are passed through 1:1, clamped to the valid OSAL and SCHED_RR range.
int osal_to_nuttx_priority(microsal::priority_t priority) noexcept
{
    const int clamped = static_cast<int>(microsal::detail::clamp_osal_priority(priority));
    const int minimum = sched_get_priority_min(SCHED_RR);
    const int maximum = sched_get_priority_max(SCHED_RR);
    if (clamped < minimum)
    {
        return minimum;
    }
    return clamped > maximum ? maximum : clamped;
}

// clock_systime_ticks() is 32 bits unless CONFIG_SYSTEM_TIME64; see tick_extender.hpp for the once-per-half-wrap
// read requirement. Only osal_clock_ticks() depends on it, and only when microsal::tick_t is wider than clock_t.
microsal::detail::tick_extender<std::make_unsigned_t<clock_t>> nuttx_tick_clock;
}  // namespace

// ---------------------------------------------------------------------------
// Shared-include macro contract for posix_rwlock.inl.
// NuttX: timed rwlock uses CLOCK_MONOTONIC via ms_to_abs_timespec.
// ---------------------------------------------------------------------------
#define OSAL_POSIX_RW_ABS(t) ms_to_abs_timespec(t)

extern "C"
{
    // ---------------------------------------------------------------------------
    // Clock
    // ---------------------------------------------------------------------------

#include "../common/posix/posix_clock.inl"

    microsal::tick_t osal_clock_ticks() noexcept
    {
        return static_cast<microsal::tick_t>(
            nuttx_tick_clock.now([] { return static_cast<std::make_unsigned_t<clock_t>>(clock_systime_ticks()); }));
    }

    std::uint32_t osal_clock_tick_period_us() noexcept
    {
        return CONFIG_USEC_PER_TICK;  // NuttX tick period in microseconds
    }

    // ---------------------------------------------------------------------------
    // Thread (pthread — NuttX pthreads are first-class)
    // ---------------------------------------------------------------------------

    struct nx_thread_ctx
    {
        void (*entry)(void*) = nullptr;
        void* arg            = nullptr;
    };

    namespace
    {
    void* nx_thread_trampoline(void* raw) noexcept
    {
        auto* ctx = static_cast<nx_thread_ctx*>(raw);
        ctx->entry(ctx->arg);
        delete ctx;
        return nullptr;
    }
    }  // namespace

    microsal::result osal_thread_create(microsal::active_traits::thread_handle_t* handle, void (*entry)(void*),
                                        void* arg, microsal::priority_t priority, microsal::affinity_t /*affinity*/,
                                        void* stack, microsal::stack_size_t stack_bytes, const char* /*name*/) noexcept
    {
        if (handle == nullptr || entry == nullptr || (stack != nullptr && stack_bytes == 0U))
        {
            return microsal::error_code::invalid_argument;
        }
        if (handle->native != nullptr)
        {
            return microsal::error_code::already_exists;
        }
        auto* ctx = new (std::nothrow) nx_thread_ctx{entry, arg};
        if (ctx == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }

        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, stack_bytes);
        if (stack != nullptr)
        {
            pthread_attr_setstack(&attr, stack, stack_bytes);
        }

        struct sched_param sp
        {
        };
        sp.sched_priority = osal_to_nuttx_priority(priority);
        pthread_attr_setschedparam(&attr, &sp);
        pthread_attr_setschedpolicy(&attr, SCHED_RR);

        auto* tid = new (std::nothrow) pthread_t;
        if (tid == nullptr)
        {
            delete ctx;
            pthread_attr_destroy(&attr);
            return microsal::error_code::out_of_resources;
        }

        const int rc = pthread_create(tid, &attr, nx_thread_trampoline, ctx);
        pthread_attr_destroy(&attr);
        if (rc != 0)
        {
            delete tid;
            delete ctx;
            return microsal::error_code::out_of_resources;
        }
        handle->native = static_cast<void*>(tid);
        return microsal::ok();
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
        auto* tid = static_cast<pthread_t*>(handle->native);
        if (pthread_join(*tid, nullptr) != 0)
        {
            return microsal::error_code::unknown;
        }
        delete tid;
        handle->native = nullptr;
        return microsal::ok();
    }

    microsal::result osal_thread_detach(microsal::active_traits::thread_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto* tid = static_cast<pthread_t*>(handle->native);
        if (pthread_detach(*tid) != 0)
        {
            return microsal::error_code::unknown;
        }
        delete tid;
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
        auto* tid = static_cast<pthread_t*>(handle->native);
        struct sched_param sp
        {
        };
        sp.sched_priority = osal_to_nuttx_priority(priority);
        return (pthread_setschedparam(*tid, SCHED_RR, &sp) == 0) ? microsal::ok() : microsal::error_code::unknown;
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
        sched_yield();
    }

    void osal_thread_sleep_ms(std::uint32_t ms) noexcept
    {
        struct timespec ts
        {
        };
        ts.tv_sec  = static_cast<time_t>(ms / 1000U);
        ts.tv_nsec = static_cast<long>((ms % 1000U) * 1'000'000L);
        while (nanosleep(&ts, &ts) == -1 && errno == EINTR)
        {
            // Resume the unslept portion after a handled signal.
        }
    }

    // ---------------------------------------------------------------------------
    // Mutex (nxmutex — NuttX native, priority inheritance built-in)
    // ---------------------------------------------------------------------------

    microsal::result osal_mutex_create(microsal::active_traits::mutex_handle_t* handle, bool /*recursive*/) noexcept
    {
        auto* m = new (std::nothrow) mutex_t;
        if (m == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }
        const int rc = nxmutex_init(m);
        if (rc < 0)
        {
            delete m;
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
        auto* m = static_cast<mutex_t*>(handle->native);
        if (nxmutex_destroy(m) < 0)
        {
            return microsal::error_code::unknown;
        }
        delete m;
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
        auto* m = static_cast<mutex_t*>(handle->native);
        if (timeout_ticks == microsal::WAIT_FOREVER)
        {
            return (nxmutex_lock(m) >= 0) ? microsal::ok() : microsal::error_code::unknown;
        }
        if (timeout_ticks == microsal::NO_WAIT)
        {
            return (nxmutex_trylock(m) >= 0) ? microsal::ok() : microsal::error_code::would_block;
        }
        // NuttX nxmutex does not have a timed lock; fall back to nxsem_clockwait
        // on the underlying semaphore (nxmutex wraps nxsem internally).
        const struct timespec abs = ms_to_abs_timespec(timeout_ticks);
        const int             rc  = nxmutex_clocklock(m, CLOCK_MONOTONIC, &abs);
        if (rc >= 0)
        {
            return microsal::ok();
        }
        return (rc == -ETIMEDOUT) ? microsal::error_code::timeout : microsal::error_code::unknown;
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
        return (nxmutex_unlock(static_cast<mutex_t*>(handle->native)) >= 0) ? microsal::ok()
                                                                            : microsal::error_code::not_owner;
    }

    // ---------------------------------------------------------------------------
    // Semaphore (nxsem — NuttX native, returns -errno directly)
    // ---------------------------------------------------------------------------

    microsal::result osal_semaphore_create(microsal::active_traits::semaphore_handle_t* handle, unsigned initial_count,
                                           unsigned max_count) noexcept
    {
        if (handle == nullptr || max_count == 0U || initial_count > max_count || max_count > SEM_VALUE_MAX)
        {
            return microsal::error_code::invalid_argument;
        }
        nx_sem_slot* slot = nullptr;
        for (auto& candidate : nx_sems)
        {
            if (!candidate.used.exchange(true, std::memory_order_acquire))
            {
                slot = &candidate;
                break;
            }
        }
        if (slot == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }
        auto* s = new (std::nothrow) sem_t;
        if (s == nullptr)
        {
            slot->used.store(false, std::memory_order_release);
            return microsal::error_code::out_of_resources;
        }
        if (nxsem_init(s, 0, static_cast<int>(initial_count)) < 0)
        {
            delete s;
            slot->used.store(false, std::memory_order_release);
            return microsal::error_code::out_of_resources;
        }
        slot->maximum = max_count;
        slot->count.store(initial_count, std::memory_order_relaxed);
        slot->id.store(s, std::memory_order_release);
        handle->native = static_cast<void*>(s);
        return microsal::ok();
    }

    microsal::result osal_semaphore_destroy(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        auto* slot = nx_sem_find(static_cast<sem_t*>(handle->native));
        if (slot == nullptr || nxsem_destroy(static_cast<sem_t*>(handle->native)) < 0)
        {
            return microsal::error_code::unknown;
        }
        delete static_cast<sem_t*>(handle->native);
        slot->id.store(nullptr, std::memory_order_release);
        slot->used.store(false, std::memory_order_release);
        handle->native = nullptr;
        return microsal::ok();
    }

    microsal::result osal_semaphore_give(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto* slot = nx_sem_find(static_cast<sem_t*>(handle->native));
        if (slot == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        const auto reserved = slot->reserve();
        if (!reserved.ok())
        {
            return reserved;
        }
        if (nxsem_post(static_cast<sem_t*>(handle->native)) < 0)
        {
            slot->count.fetch_sub(1U, std::memory_order_relaxed);
            return microsal::error_code::unknown;
        }
        return microsal::ok();
    }

    microsal::result osal_semaphore_give_isr(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        return osal_semaphore_give(handle);  // nxsem_post is ISR-safe in NuttX
    }

    // Uses nxsem_wait() (forever), nxsem_trywait() (NO_WAIT), or
    // nxsem_clockwait() (timed); restarts on EINTR for blocking wait.
    microsal::result osal_semaphore_take(microsal::active_traits::semaphore_handle_t* handle,
                                         microsal::tick_t                             timeout_ticks) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto* s = static_cast<sem_t*>(handle->native);
        if (timeout_ticks == microsal::WAIT_FOREVER)
        {
            int rc = 0;
            do
            {
                rc = nxsem_wait(s);
            } while (rc == -EINTR);
            if (rc >= 0)
            {
                nx_sem_find(s)->count.fetch_sub(1U, std::memory_order_relaxed);
            }
            return (rc >= 0) ? microsal::ok() : microsal::error_code::unknown;
        }
        if (timeout_ticks == microsal::NO_WAIT)
        {
            if (nxsem_trywait(s) < 0)
            {
                return microsal::error_code::would_block;
            }
            nx_sem_find(s)->count.fetch_sub(1U, std::memory_order_relaxed);
            return microsal::ok();
        }
        const struct timespec abs = ms_to_abs_timespec(timeout_ticks);
        const int             rc  = nxsem_clockwait(s, CLOCK_MONOTONIC, &abs);
        if (rc >= 0)
        {
            nx_sem_find(s)->count.fetch_sub(1U, std::memory_order_relaxed);
            return microsal::ok();
        }
        return (rc == -ETIMEDOUT) ? microsal::error_code::timeout : microsal::error_code::unknown;
    }

    microsal::result osal_semaphore_try_take(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        return osal_semaphore_take(handle, microsal::NO_WAIT);
    }

    // ---------------------------------------------------------------------------
    // Queue — NuttX POSIX message queue (mq_*)
    // ---------------------------------------------------------------------------

    struct nx_queue_obj
    {
        mqd_t                   mq;
        std::size_t             item_size;
        std::size_t             capacity;
        std::size_t             count;
        mutable pthread_mutex_t mutex;
        pthread_cond_t          not_full;
        pthread_cond_t          not_empty;
        bool                    cache_valid;
        std::uint8_t*           cache;
    };

    namespace
    {
    int g_nx_mq_counter = 0;
    }  // namespace

    // The name is immediately unlinked so the queue is destroyed when closed.
    // A small front-item cache plus condvars preserve OSAL peek/count semantics
    // even though POSIX mqueues do not natively support non-destructive peek.
    microsal::result osal_queue_create(microsal::active_traits::queue_handle_t* handle, void* /*buffer*/,
                                       std::size_t item_size, std::size_t capacity) noexcept
    {
        assert(handle != nullptr && item_size > 0 && capacity > 0);
        auto* q = new (std::nothrow) nx_queue_obj{};
        if (q == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }

        q->cache = new (std::nothrow) std::uint8_t[item_size];
        if (q->cache == nullptr)
        {
            delete q;
            return microsal::error_code::out_of_resources;
        }

        if (pthread_mutex_init(&q->mutex, nullptr) != 0)
        {
            delete[] q->cache;
            delete q;
            return microsal::error_code::out_of_resources;
        }

        if (cond_init_monotonic(&q->not_full) != 0)
        {
            pthread_mutex_destroy(&q->mutex);
            delete[] q->cache;
            delete q;
            return microsal::error_code::out_of_resources;
        }

        if (cond_init_monotonic(&q->not_empty) != 0)
        {
            pthread_cond_destroy(&q->not_full);
            pthread_mutex_destroy(&q->mutex);
            delete[] q->cache;
            delete q;
            return microsal::error_code::out_of_resources;
        }

        // Generate a unique name for the POSIX mqueue.
        char name[32];
        snprintf(name, sizeof(name), "/osal_q_%d",
                 g_nx_mq_counter++);  // NOLINT(cert-err33-c,cppcoreguidelines-pro-type-vararg)

        struct mq_attr attr
        {
        };
        attr.mq_maxmsg  = static_cast<long>(capacity);
        attr.mq_msgsize = static_cast<long>(item_size);

        q->mq = mq_open(name, O_RDWR | O_CREAT | O_EXCL | O_NONBLOCK,  // NOLINT(cppcoreguidelines-pro-type-vararg)
                        0600, &attr);
        if (q->mq == (mqd_t)-1)
        {
            pthread_cond_destroy(&q->not_empty);
            pthread_cond_destroy(&q->not_full);
            pthread_mutex_destroy(&q->mutex);
            delete[] q->cache;
            delete q;
            return microsal::error_code::out_of_resources;
        }
        (void)mq_unlink(name);  // unlink so it disappears when closed
        q->item_size   = item_size;
        q->capacity    = capacity;
        q->count       = 0U;
        q->cache_valid = false;
        handle->native = static_cast<void*>(q);
        return microsal::ok();
    }

    microsal::result osal_queue_destroy(microsal::active_traits::queue_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        auto* q = static_cast<nx_queue_obj*>(handle->native);
        mq_close(q->mq);
        pthread_cond_destroy(&q->not_empty);
        pthread_cond_destroy(&q->not_full);
        pthread_mutex_destroy(&q->mutex);
        delete[] q->cache;
        delete q;
        handle->native = nullptr;
        return microsal::ok();
    }

    [[nodiscard]] static microsal::result queue_wait(nx_queue_obj& queue, bool sending, microsal::tick_t ticks) noexcept
    {
        return microsal::detail::lock_ready_queue(
            queue, sending, ticks, ms_to_abs_timespec_cond,
            [](pthread_mutex_t* mutex, const timespec&, microsal::tick_t budget) noexcept
            {
                const auto abs = microsal::detail::backend_timeout_adapter::to_abs_timespec(CLOCK_REALTIME, budget);
                return pthread_mutex_timedlock(mutex, &abs);
            });
    }

    microsal::result osal_queue_send(microsal::active_traits::queue_handle_t* handle, const void* item,
                                     microsal::tick_t timeout_ticks) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto* q = static_cast<nx_queue_obj*>(handle->native);

        if (const auto status = queue_wait(*q, true, timeout_ticks); !status.ok())
        {
            return status;
        }

        const int rc = mq_send(q->mq, static_cast<const char*>(item), q->item_size, 0);
        if (rc != 0)
        {
            const int err = errno;
            pthread_mutex_unlock(&q->mutex);
            if (err == EAGAIN)
            {
                return (timeout_ticks == microsal::NO_WAIT) ? microsal::error_code::would_block
                                                            : microsal::error_code::timeout;
            }
            return microsal::error_code::unknown;
        }

        ++q->count;
        pthread_cond_signal(&q->not_empty);
        pthread_mutex_unlock(&q->mutex);
        return microsal::ok();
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
        auto* q = static_cast<nx_queue_obj*>(handle->native);

        if (const auto status = queue_wait(*q, false, timeout_ticks); !status.ok())
        {
            return status;
        }

        if (q->cache_valid)
        {
            std::memcpy(item, q->cache, q->item_size);
            q->cache_valid = false;
            --q->count;
            pthread_cond_signal(&q->not_full);
            pthread_mutex_unlock(&q->mutex);
            return microsal::ok();
        }

        const ssize_t rc = mq_receive(q->mq, static_cast<char*>(item), q->item_size, nullptr);
        if (rc < 0)
        {
            const int err = errno;
            pthread_mutex_unlock(&q->mutex);
            if (err == EAGAIN)
            {
                return (timeout_ticks == microsal::NO_WAIT) ? microsal::error_code::would_block
                                                            : microsal::error_code::timeout;
            }
            return microsal::error_code::unknown;
        }

        --q->count;
        pthread_cond_signal(&q->not_full);
        pthread_mutex_unlock(&q->mutex);
        return microsal::ok();
    }

    microsal::result osal_queue_receive_isr(microsal::active_traits::queue_handle_t* handle, void* item) noexcept
    {
        return osal_queue_receive(handle, item, microsal::NO_WAIT);
    }

    // POSIX mqueues do not natively support peek, so the backend caches
    // the current front item until the next receive consumes it.
    microsal::result osal_queue_peek(microsal::active_traits::queue_handle_t* handle, void* item,
                                     microsal::tick_t timeout_ticks) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }

        auto* q = static_cast<nx_queue_obj*>(handle->native);
        if (const auto status = queue_wait(*q, false, timeout_ticks); !status.ok())
        {
            return status;
        }

        if (!q->cache_valid)
        {
            const ssize_t rc = mq_receive(q->mq, reinterpret_cast<char*>(q->cache), q->item_size, nullptr);
            if (rc < 0)
            {
                const int err = errno;
                pthread_mutex_unlock(&q->mutex);
                if (err == EAGAIN)
                {
                    return (timeout_ticks == microsal::NO_WAIT) ? microsal::error_code::would_block
                                                                : microsal::error_code::timeout;
                }
                return microsal::error_code::unknown;
            }
            q->cache_valid = true;
        }

        std::memcpy(item, q->cache, q->item_size);
        pthread_mutex_unlock(&q->mutex);
        return microsal::ok();
    }

    std::size_t osal_queue_count(const microsal::active_traits::queue_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return 0U;
        }
        const auto* q = static_cast<const nx_queue_obj*>(handle->native);
        pthread_mutex_lock(&q->mutex);
        const std::size_t count = q->count;
        pthread_mutex_unlock(&q->mutex);
        return count;
    }

    std::size_t osal_queue_free(const microsal::active_traits::queue_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return 0U;
        }
        const auto* q = static_cast<const nx_queue_obj*>(handle->native);
        pthread_mutex_lock(&q->mutex);
        const std::size_t free_slots = q->capacity - q->count;
        pthread_mutex_unlock(&q->mutex);
        return free_slots;
    }

    // ---------------------------------------------------------------------------
    // Timer (NuttX work queue — avoids spawning a thread per timer)
    // ---------------------------------------------------------------------------

    // Timers are dispatched on the LPWORK queue; auto-reload re-queues on each expiry.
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
        long idx = -1;
        for (long i = 0; i < OSAL_NX_MAX_TIMERS; ++i)
        {
            if (!nx_timer_ctxs[i].used.exchange(true, std::memory_order_acquire))
            {
                idx = i;
                break;
            }
        }
        if (idx < 0)
        {
            return microsal::error_code::out_of_resources;
        }

        auto& ctx = nx_timer_ctxs[idx];
        std::memset(&ctx.work, 0, sizeof(ctx.work));
        ctx.fn           = callback;
        ctx.arg          = arg;
        ctx.period_ticks = static_cast<uint32_t>(period_ticks);
        ctx.auto_reload  = auto_reload;
        ctx.active       = false;
        ctx.callback_gate.store(false, std::memory_order_relaxed);

        handle->native = reinterpret_cast<void*>(static_cast<intptr_t>(idx + 1));
        return microsal::ok();
    }

    microsal::result osal_timer_destroy(microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        const long idx = static_cast<long>(reinterpret_cast<intptr_t>(handle->native)) - 1;
        if (idx >= 0 && idx < OSAL_NX_MAX_TIMERS)
        {
            auto&      ctx     = nx_timer_ctxs[idx];
            const auto stopped = osal_timer_stop(handle);
            if (!stopped.ok())
            {
                return stopped;
            }
            ctx.arg = nullptr;
            ctx.fn  = nullptr;
            ctx.used.store(false, std::memory_order_release);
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
        const long idx = static_cast<long>(reinterpret_cast<intptr_t>(handle->native)) - 1;
        if (idx < 0 || idx >= OSAL_NX_MAX_TIMERS || nx_timer_ctxs[idx].fn == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto& ctx = nx_timer_ctxs[idx];
        if (ctx.active.load(std::memory_order_acquire) || ctx.callback_gate.load(std::memory_order_acquire))
        {
            return microsal::error_code::not_supported;
        }
        ctx.active   = true;
        const int rc = work_queue(LPWORK, &ctx.work, nx_timer_worker, &ctx,
                                  ctx.period_ticks);  // NOLINT(cppcoreguidelines-init-variables)
        if (rc < 0)
        {
            ctx.active.store(false, std::memory_order_release);
        }
        return (rc >= 0) ? microsal::ok() : microsal::error_code::unknown;
    }

    microsal::result osal_timer_stop(microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        const long idx = static_cast<long>(reinterpret_cast<intptr_t>(handle->native)) - 1;
        if (idx < 0 || idx >= OSAL_NX_MAX_TIMERS)
        {
            return microsal::error_code::not_initialized;
        }
        auto& ctx = nx_timer_ctxs[idx];
        if (ctx.callback_gate.exchange(true, std::memory_order_acquire))
        {
            return microsal::error_code::would_block;
        }
        // The gate excludes periodic requeue. Synchronous cancellation
        // also fences a worker dequeued before it could acquire the gate.
        ctx.active       = false;
        const int status = work_cancel_sync(LPWORK, &ctx.work);
        ctx.callback_gate.store(false, std::memory_order_release);
        if (status < 0 && status != -ENOENT)
        {
            return microsal::error_code::unknown;
        }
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
        const long idx = static_cast<long>(reinterpret_cast<intptr_t>(handle->native)) - 1;
        if (idx < 0 || idx >= OSAL_NX_MAX_TIMERS)
        {
            return microsal::error_code::not_initialized;
        }
        if (nx_timer_ctxs[idx].active.load(std::memory_order_acquire))
        {
            return microsal::error_code::not_supported;
        }
        if (new_period_ticks == 0U || new_period_ticks == microsal::WAIT_FOREVER || new_period_ticks > UINT32_MAX)
        {
            return microsal::error_code::invalid_argument;
        }
        if (nx_timer_ctxs[idx].callback_gate.exchange(true, std::memory_order_acquire))
        {
            return microsal::error_code::not_supported;
        }
        nx_timer_ctxs[idx].period_ticks = static_cast<uint32_t>(new_period_ticks);
        nx_timer_ctxs[idx].callback_gate.store(false, std::memory_order_release);
        return microsal::ok();
    }

    bool osal_timer_is_active(const microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return false;
        }
        const long idx = static_cast<long>(reinterpret_cast<intptr_t>(handle->native)) - 1;
        if (idx < 0 || idx >= OSAL_NX_MAX_TIMERS)
        {
            return false;
        }
        return nx_timer_ctxs[idx].active;
    }

    // ---------------------------------------------------------------------------
    // Event flags (emulated — shared OSAL mutex + per-waiter semaphores)
    // ---------------------------------------------------------------------------
#include "../common/emulated_event_flags.inl"

    // ---------------------------------------------------------------------------
    // Condition variable (nxsem-based — atomically unlocks nxmutex + waits)
    // ---------------------------------------------------------------------------

    struct nx_condvar_obj
    {
        sem_t            sem{};  ///< NuttX semaphore for condvar signalling.
        std::atomic<int> nwaiters{0};
    };

    microsal::result osal_condvar_create(microsal::active_traits::condvar_handle_t* handle) noexcept
    {
        if (handle == nullptr)
        {
            return microsal::error_code::invalid_argument;
        }
        auto* obj = new (std::nothrow) nx_condvar_obj{};
        if (obj == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }
        nxsem_init(&obj->sem, 0, 0);
        obj->nwaiters.store(0, std::memory_order_relaxed);
        handle->native = static_cast<void*>(obj);
        return microsal::ok();
    }

    microsal::result osal_condvar_destroy(microsal::active_traits::condvar_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        auto* obj = static_cast<nx_condvar_obj*>(handle->native);
        if (nxsem_destroy(&obj->sem) < 0)
        {
            return microsal::error_code::unknown;
        }
        delete obj;
        handle->native = nullptr;
        return microsal::ok();
    }

    microsal::result osal_condvar_wait(microsal::active_traits::condvar_handle_t* handle,
                                       microsal::active_traits::mutex_handle_t*   mutex,
                                       microsal::tick_t                           timeout) noexcept
    {
        if (handle == nullptr || handle->native == nullptr || mutex == nullptr || mutex->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto* obj = static_cast<nx_condvar_obj*>(handle->native);
        auto* mtx = static_cast<mutex_t*>(mutex->native);
        (void)obj->nwaiters.fetch_add(1, std::memory_order_relaxed);
        nxmutex_unlock(mtx);
        int rc = 0;
        if (timeout == microsal::WAIT_FOREVER)
        {
            do
            {
                rc = nxsem_wait(&obj->sem);
            } while (rc == -EINTR);
        }
        else
        {
            const struct timespec abs = ms_to_abs_timespec(timeout);
            rc                        = nxsem_clockwait(&obj->sem, CLOCK_MONOTONIC, &abs);
        }
        (void)obj->nwaiters.fetch_sub(1, std::memory_order_relaxed);
        nxmutex_lock(mtx);
        if (rc >= 0)
        {
            return microsal::ok();
        }
        if (rc == -ETIMEDOUT)
        {
            return microsal::error_code::timeout;
        }
        return microsal::error_code::unknown;
    }

    microsal::result osal_condvar_notify_one(microsal::active_traits::condvar_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto* obj = static_cast<nx_condvar_obj*>(handle->native);
        if (obj->nwaiters.load(std::memory_order_relaxed) > 0)
        {
            nxsem_post(&obj->sem);
        }
        return microsal::ok();
    }

    microsal::result osal_condvar_notify_all(microsal::active_traits::condvar_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto*     obj = static_cast<nx_condvar_obj*>(handle->native);
        const int n   = obj->nwaiters.load(std::memory_order_relaxed);
        for (int i = 0; i < n; ++i)
        {
            nxsem_post(&obj->sem);
        }
        return microsal::ok();
    }

    // ---------------------------------------------------------------------------
    // Wait-set — NuttX supports poll() (POSIX)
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
    // Work queue (native — NuttX work_queue() API)
    // ---------------------------------------------------------------------------

#include "nuttx_work_queue.inl"

    // ---------------------------------------------------------------------------
    // Memory pool (emulated — bitmap + mutex + counting semaphore)
    // ---------------------------------------------------------------------------

#include "../common/emulated_memory_pool.inl"

    // ---------------------------------------------------------------------------
    // Read-write lock (native — pthread_rwlock_t)
    // ---------------------------------------------------------------------------
#include "../common/posix/posix_rwlock.inl"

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
#include "../common/posix/posix_barrier.inl"

    // ---------------------------------------------------------------------------
    // Task notification
    // ---------------------------------------------------------------------------
#include "../common/emulated_task_notify.inl"

}  // extern "C"
