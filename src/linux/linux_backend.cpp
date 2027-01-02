// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file linux_backend.cpp
/// @brief Linux-specific OSAL backend — extends the POSIX backend with
///        Linux-only syscalls for higher-performance primitives.
///
///          Specific Linux extensions used:
///          - `timerfd_create` + `epoll_wait` for the wait_set
///          - `eventfd` for event_flags ISR-safe path
///          - `epoll_create1`/`epoll_ctl`/`epoll_wait` for wait_set
///          - `sched_setaffinity` / `pthread_setaffinity_np` for affinity
///          - `pthread_timedjoin_np` for timed join
///
///          All other primitives (mutex, semaphore, queue, timer, clock)
///          delegate to the same code as posix_backend.cpp — they are
///          re-implemented here directly rather than added via #include to
///          avoid violating ODR if both backends were somehow linked.
///
// Ensure glibc exposes Linux-specific APIs (sem_clockwait, pthread_mutex_clocklock, etc.).
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#ifndef OSAL_BACKEND_LINUX
#define OSAL_BACKEND_LINUX
#endif
#include <microsal/microsal.hpp>
#include "../common/backend_timeout_adapter.hpp"
#include "../common/pthread_queue_wait.hpp"
#include "../common/posix/posix_mutex_policy.hpp"
#include "../common/posix/posix_thread_attributes.hpp"

// Linux-only headers
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/timerfd.h>
#include <sched.h>
#include <unistd.h>
#include <pthread.h>
#include <semaphore.h>
#include <ctime>
#include <poll.h>
#include <cerrno>
#include <cassert>
#include <cstring>
#include <cstdlib>
#include <cstdio>
#include <cstdint>
#include <atomic>
#include <new>
#include <algorithm>

// ---------------------------------------------------------------------------
// Internal helpers
// ---------------------------------------------------------------------------

namespace
{

template<typename Handle>
[[nodiscard]] constexpr bool handle_is_null(const Handle* handle) noexcept
{
    return (handle == nullptr) || (handle->native == nullptr);
}

constexpr int          kLinuxMaxAffinityCpus      = 64;
constexpr std::int64_t kNanosecondsPerMillisecond = 1'000'000LL;
constexpr std::int64_t kNanosecondsPerSecond      = 1'000'000'000LL;

[[nodiscard]] std::int64_t timespec_to_nanoseconds(const timespec& ts) noexcept
{
    return (static_cast<std::int64_t>(ts.tv_sec) * kNanosecondsPerSecond) + static_cast<std::int64_t>(ts.tv_nsec);
}

template<typename NativeThreadId>
[[nodiscard]] microsal::thread_id_t native_thread_id_token(const NativeThreadId& native_id) noexcept
{
    constexpr std::uint64_t kFnvOffset = 1469598103934665603ULL;
    constexpr std::uint64_t kFnvPrime  = 1099511628211ULL;

    std::uint64_t     hash  = kFnvOffset;
    const auto* const bytes = reinterpret_cast<const unsigned char*>(&native_id);
    for (std::size_t i = 0; i < sizeof(native_id); ++i)
    {
        hash ^= static_cast<std::uint64_t>(bytes[i]);
        hash *= kFnvPrime;
    }

    if constexpr (sizeof(microsal::thread_id_t) >= sizeof(hash))
    {
        return static_cast<microsal::thread_id_t>(hash);
    }
    else
    {
        return static_cast<microsal::thread_id_t>(hash ^ (hash >> 32U));
    }
}

[[nodiscard]] microsal::priority_t native_priority_to_osal(int policy, int native_priority) noexcept
{
    const int max_p = sched_get_priority_max(policy);
    const int min_p = sched_get_priority_min(policy);
    if (max_p <= min_p)
    {
        return microsal::PRIORITY_NORMAL;
    }
    return microsal::detail::step_to_osal_priority(native_priority - min_p, max_p - min_p);
}

[[nodiscard]] microsal::affinity_t cpu_set_to_affinity_mask(const cpu_set_t& cpuset) noexcept
{
    constexpr int kRepresentableAffinityCpus = 32;

    microsal::affinity_t affinity = 0U;
    bool                 all_set  = true;
    for (int cpu = 0; cpu < kRepresentableAffinityCpus; ++cpu)
    {
        if (CPU_ISSET(cpu, &cpuset))
        {
            affinity |= (1U << static_cast<unsigned>(cpu));
        }
        else
        {
            all_set = false;
        }
    }

    return all_set ? microsal::AFFINITY_ANY : affinity;
}

[[nodiscard]] timespec ms_to_abs_timespec(microsal::tick_t t) noexcept
{
    return microsal::detail::backend_timeout_adapter::to_abs_timespec(CLOCK_MONOTONIC, t);
}

int cond_init_monotonic(pthread_cond_t* cond) noexcept
{
    pthread_condattr_t attr{};
    const int          initialized = pthread_condattr_init(&attr);
    if (initialized != 0)
    {
        return initialized;
    }
    const int clock_status = pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    const int rc           = clock_status == 0 ? pthread_cond_init(cond, &attr) : clock_status;
    pthread_condattr_destroy(&attr);
    return rc;
}

#include "../common/posix/queue_lifetime.inl"

struct linux_thread_ctx
{
    void (*entry)(void*);
    void* arg;
};

void* linux_thread_entry(void* raw) noexcept
{
    auto* const ctx = static_cast<linux_thread_ctx*>(raw);
    if (ctx == nullptr)
    {
        return nullptr;
    }

    ctx->entry(ctx->arg);
    delete ctx;
    return nullptr;
}

struct linux_queue_obj
{
    queue_lifetime          lifetime;
    unsigned                sleepers{};
    mutable pthread_mutex_t mutex;
    pthread_cond_t          not_full;
    pthread_cond_t          not_empty;
    std::uint8_t*           buf;
    std::size_t             item_size, capacity, head, tail, count;
};

struct linux_timer_ctx
{
    osal_timer_callback_t fn;
    void*                 arg;
    int                   timerfd;
    int                   shutdown_fd;  ///< eventfd used for clean thread shutdown.
    pthread_t             watcher;
    std::atomic<bool>     running;
    std::atomic<bool>     release_from_watcher;
    std::atomic<bool>     watcher_started;
    bool                  auto_reload;
    struct itimerspec     spec;
};

void linux_timer_release(linux_timer_ctx* ctx) noexcept
{
    close(ctx->timerfd);
    close(ctx->shutdown_fd);
    delete ctx;
}

void* linux_timer_watcher(void* raw) noexcept
{
    auto* const ctx = static_cast<linux_timer_ctx*>(raw);
    if (ctx == nullptr)
    {
        return nullptr;
    }

    struct pollfd fds[2]{};
    fds[0].fd     = ctx->timerfd;
    fds[0].events = POLLIN;
    fds[1].fd     = ctx->shutdown_fd;
    fds[1].events = POLLIN;

    for (;;)
    {
        if (!ctx->running.load(std::memory_order_acquire))
        {
            break;
        }
        const int ret = poll(fds, 2, -1);
        if (ret <= 0)
        {
            continue;
        }

        // Shutdown signalled — exit immediately.
        if ((fds[1].revents & POLLIN) != 0)
        {
            break;
        }

        if ((fds[0].revents & POLLIN) != 0)
        {
            std::uint64_t exp{0U};
            const ssize_t n = read(ctx->timerfd, &exp, sizeof(exp));
            if ((n == static_cast<ssize_t>(sizeof(exp))) && (ctx->fn != nullptr))
            {
                ctx->fn(ctx->arg);
            }
        }
    }

    if (ctx->release_from_watcher.load(std::memory_order_acquire))
    {
        (void)pthread_detach(pthread_self());
        linux_timer_release(ctx);
    }
    return nullptr;
}

struct linux_wait_set_obj
{
    int epfd;
};

[[nodiscard]] microsal::result queue_wait(linux_queue_obj& queue, bool sending, microsal::tick_t ticks) noexcept
{
    return microsal::detail::lock_ready_queue(
        queue, sending, ticks, ms_to_abs_timespec,
        [](pthread_mutex_t* mutex, const timespec& deadline, microsal::tick_t) noexcept
        { return pthread_mutex_clocklock(mutex, CLOCK_MONOTONIC, &deadline); });
}

}  // namespace

// ---------------------------------------------------------------------------
// Shared-include macro contracts for posix_rwlock.inl, posix_condvar.inl,
// and posix_pthread_work_queue.inl.
// Standard timed rwlocks use CLOCK_REALTIME; condition variables use CLOCK_MONOTONIC.
// ---------------------------------------------------------------------------
#define OSAL_POSIX_RW_ABS(t) microsal::detail::backend_timeout_adapter::to_abs_timespec(CLOCK_REALTIME, t)
#define OSAL_POSIX_COND_ABS(t) ms_to_abs_timespec(t)

extern "C"
{
    // ---------------------------------------------------------------------------
    // Clock (Linux CLOCK_MONOTONIC / CLOCK_REALTIME)
    // ---------------------------------------------------------------------------

#include "../common/posix/posix_clock.inl"

    microsal::tick_t osal_clock_ticks() noexcept
    {
        return static_cast<microsal::tick_t>(osal_clock_monotonic_ms());
    }

    std::uint32_t osal_clock_tick_period_us() noexcept
    {
        return 1'000U;
    }

    std::int64_t osal_clock_high_resolution_ns() noexcept
    {
        timespec ts{};
        if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        {
            return osal_clock_monotonic_ms() * kNanosecondsPerMillisecond;
        }
        return timespec_to_nanoseconds(ts);
    }

    std::int64_t osal_clock_high_resolution_resolution_ns() noexcept
    {
        timespec ts{};
        if (clock_getres(CLOCK_MONOTONIC, &ts) != 0)
        {
            return kNanosecondsPerMillisecond;
        }
        const std::int64_t resolution_ns = timespec_to_nanoseconds(ts);
        return (resolution_ns > 0) ? resolution_ns : 1LL;
    }

    // ---------------------------------------------------------------------------
    // Thread (identical to POSIX, plus affinity via sched_setaffinity)
    // ---------------------------------------------------------------------------

    // Calls pthread_setname_np() if name is non-null.
    // Calls pthread_setaffinity_np() if affinity != AFFINITY_ANY.
    microsal::result osal_thread_create(microsal::active_traits::thread_handle_t* handle, void (*entry)(void*),
                                        void* arg, microsal::priority_t priority, microsal::affinity_t affinity,
                                        void* stack, microsal::stack_size_t stack_bytes, const char* name) noexcept
    {
        if (handle == nullptr || entry == nullptr)
        {
            return microsal::error_code::invalid_argument;
        }
        if (handle->native != nullptr)
        {
            return microsal::error_code::already_exists;
        }
        auto* ctx = new (std::nothrow) linux_thread_ctx{entry, arg};
        if (ctx == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }

        auto* thread_id = new (std::nothrow) pthread_t{};
        if (thread_id == nullptr)
        {
            delete ctx;
            return microsal::error_code::out_of_resources;
        }

        pthread_attr_t attr{};
        const int      initialized = pthread_attr_init(&attr);
        int            rc          = initialized;
        if (rc == 0)
        {
            rc = microsal::detail::configure_pthread_thread_attributes(&attr, priority, affinity, stack, stack_bytes);
        }
        if (rc == 0)
        {
            rc = pthread_create(thread_id, &attr, linux_thread_entry, ctx);
        }
        if (initialized == 0)
        {
            (void)pthread_attr_destroy(&attr);
        }
        if (rc != 0)
        {
            delete ctx;
            delete thread_id;
            return microsal::detail::pthread_mutex_status(rc);
        }

        if (name != nullptr)
        {
            pthread_setname_np(*thread_id, name);
        }

        handle->native = thread_id;
        return microsal::ok();
    }

    microsal::result osal_thread_join(microsal::active_traits::thread_handle_t* handle,
                                      microsal::tick_t                          timeout) noexcept
    {
        if (handle_is_null(handle)) [[unlikely]]
        {
            return microsal::error_code::not_initialized;
        }
        auto* const thread_id = static_cast<pthread_t*>(handle->native);
        if (timeout == microsal::WAIT_FOREVER)
        {
            if (pthread_join(*thread_id, nullptr) != 0)
            {
                return microsal::error_code::unknown;
            }
            delete thread_id;
            handle->native = nullptr;
            return microsal::ok();
        }
        const struct timespec abs = microsal::detail::backend_timeout_adapter::to_abs_timespec(CLOCK_REALTIME, timeout);
        const int             rc  = pthread_timedjoin_np(*thread_id, nullptr, &abs);
        if (rc == 0)
        {
            delete thread_id;
            handle->native = nullptr;
            return microsal::ok();
        }
        return (rc == ETIMEDOUT) ? microsal::error_code::timeout : microsal::error_code::unknown;
    }

    microsal::result osal_thread_detach(microsal::active_traits::thread_handle_t* handle) noexcept
    {
        if (handle_is_null(handle)) [[unlikely]]
        {
            return microsal::error_code::not_initialized;
        }
        auto* const thread_id = static_cast<pthread_t*>(handle->native);
        if (pthread_detach(*thread_id) != 0)
        {
            return microsal::error_code::unknown;
        }
        delete thread_id;
        handle->native = nullptr;
        return microsal::ok();
    }

    microsal::result osal_thread_get_id(const microsal::active_traits::thread_handle_t* handle,
                                        microsal::thread_id_t*                          out_id) noexcept
    {
        if (out_id == nullptr)
        {
            return microsal::error_code::invalid_argument;
        }

        pthread_t thread_id = pthread_self();
        if (handle != nullptr)
        {
            if (handle->native == nullptr)
            {
                return microsal::error_code::not_initialized;
            }
            thread_id = *static_cast<const pthread_t*>(handle->native);
        }

        *out_id = native_thread_id_token(thread_id);
        return microsal::ok();
    }

    microsal::result osal_thread_get_priority(const microsal::active_traits::thread_handle_t* handle,
                                              microsal::priority_t*                           out_priority) noexcept
    {
        if (out_priority == nullptr)
        {
            return microsal::error_code::invalid_argument;
        }

        pthread_t thread_id = pthread_self();
        if (handle != nullptr)
        {
            if (handle->native == nullptr)
            {
                return microsal::error_code::not_initialized;
            }
            thread_id = *static_cast<const pthread_t*>(handle->native);
        }

        struct sched_param sp
        {
        };
        int policy = 0;
        if (pthread_getschedparam(thread_id, &policy, &sp) != 0)
        {
            return microsal::error_code::unknown;
        }

        *out_priority = native_priority_to_osal(policy, sp.sched_priority);
        return microsal::ok();
    }

    microsal::result osal_thread_get_affinity(const microsal::active_traits::thread_handle_t* handle,
                                              microsal::affinity_t*                           out_affinity) noexcept
    {
        if (out_affinity == nullptr)
        {
            return microsal::error_code::invalid_argument;
        }

        pthread_t thread_id = pthread_self();
        if (handle != nullptr)
        {
            if (handle->native == nullptr)
            {
                return microsal::error_code::not_initialized;
            }
            thread_id = *static_cast<const pthread_t*>(handle->native);
        }

        cpu_set_t cpuset{};
        if (pthread_getaffinity_np(thread_id, sizeof(cpuset), &cpuset) != 0)
        {
            return microsal::error_code::unknown;
        }

        *out_affinity = cpu_set_to_affinity_mask(cpuset);
        return microsal::ok();
    }

    microsal::result osal_thread_current_cpu(std::uint32_t* out_cpu) noexcept
    {
        if (out_cpu == nullptr)
        {
            return microsal::error_code::invalid_argument;
        }

        const int cpu = sched_getcpu();
        if (cpu < 0)
        {
            return microsal::error_code::unknown;
        }

        *out_cpu = static_cast<std::uint32_t>(cpu);
        return microsal::ok();
    }

    // Linux pthreads do not expose a portable low-watermark metric,
    // so the draft API remains unsupported on this backend.
    microsal::result osal_thread_stack_low_watermark_bytes(const microsal::active_traits::thread_handle_t* /*handle*/,
                                                           std::size_t* out_bytes) noexcept
    {
        if (out_bytes != nullptr)
        {
            *out_bytes = 0U;
        }
        return microsal::error_code::not_supported;
    }

    // Uses CLOCK_THREAD_CPUTIME_ID for the current thread and
    // pthread_getcpuclockid() for an arbitrary joinable thread.
    microsal::result osal_thread_execution_time_us(const microsal::active_traits::thread_handle_t* handle,
                                                   std::int64_t*                                   out_us) noexcept
    {
        if (out_us == nullptr)
        {
            return microsal::error_code::invalid_argument;
        }

        clockid_t clock_id = CLOCK_THREAD_CPUTIME_ID;
        if (handle != nullptr)
        {
            if (handle->native == nullptr)
            {
                return microsal::error_code::not_initialized;
            }
            const auto* const thread_id = static_cast<const pthread_t*>(handle->native);
            if (pthread_getcpuclockid(*thread_id, &clock_id) != 0)
            {
                return microsal::error_code::unknown;
            }
        }

        timespec ts{};
        if (clock_gettime(clock_id, &ts) != 0)
        {
            return microsal::error_code::unknown;
        }

        *out_us =
            (static_cast<std::int64_t>(ts.tv_sec) * 1'000'000LL) + (static_cast<std::int64_t>(ts.tv_nsec) / 1'000LL);
        return microsal::ok();
    }

    microsal::result osal_thread_set_priority(microsal::active_traits::thread_handle_t* handle,
                                              microsal::priority_t                      priority) noexcept
    {
        if (handle_is_null(handle)) [[unlikely]]
        {
            return microsal::error_code::not_initialized;
        }
        auto* const thread_id = static_cast<pthread_t*>(handle->native);
        struct sched_param sp
        {
        };
        int policy{0};
        pthread_getschedparam(*thread_id, &policy, &sp);
        sp.sched_priority = sched_get_priority_min(policy) +
                            microsal::detail::osal_priority_to_step(priority, sched_get_priority_max(policy) -
                                                                                  sched_get_priority_min(policy));
        return (pthread_setschedparam(*thread_id, policy, &sp) == 0) ? microsal::ok()
                                                                     : microsal::error_code::permission_denied;
    }

    microsal::result osal_thread_set_affinity(microsal::active_traits::thread_handle_t* handle,
                                              microsal::affinity_t                      affinity) noexcept
    {
        if (handle_is_null(handle)) [[unlikely]]
        {
            return microsal::error_code::not_initialized;
        }
        auto* const thread_id = static_cast<pthread_t*>(handle->native);
        cpu_set_t   cpuset{};
        CPU_ZERO(&cpuset);
        for (int cpu = 0; cpu < kLinuxMaxAffinityCpus; ++cpu)
        {
            if (affinity == microsal::AFFINITY_ANY ||
                (cpu < 32 && (affinity & (1U << static_cast<unsigned>(cpu))) != 0U))
            {
                CPU_SET(cpu, &cpuset);
            }
        }
        return (pthread_setaffinity_np(*thread_id, sizeof(cpuset), &cpuset) == 0) ? microsal::ok()
                                                                                  : microsal::error_code::unknown;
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
        const auto nanoseconds = static_cast<std::int64_t>(ms % 1000U) * kNanosecondsPerMillisecond;
        struct timespec ts
        {
            static_cast<time_t>(ms / 1000U), static_cast<decltype(timespec{}.tv_nsec)>(nanoseconds),
        };
        while (nanosleep(&ts, &ts) == -1 && errno == EINTR)
        {
            // Resume the unslept portion after a handled signal.
        }
    }

    // ---------------------------------------------------------------------------
    // Mutex, Semaphore, Queue — identical to posix_backend
    // ---------------------------------------------------------------------------

    microsal::result osal_mutex_create(microsal::active_traits::mutex_handle_t* handle, bool recursive) noexcept
    {
        return microsal::detail::create_pthread_mutex(
            handle, {recursive ? microsal::mutex_type::recursive : microsal::mutex_type::normal});
    }

    microsal::result osal_mutex_destroy(microsal::active_traits::mutex_handle_t* handle) noexcept
    {
        if (handle_is_null(handle)) [[unlikely]]
        {
            return microsal::ok();
        }
        const int status = pthread_mutex_destroy(static_cast<pthread_mutex_t*>(handle->native));
        if (status != 0)
        {
            return microsal::detail::pthread_mutex_status(status);
        }
        delete static_cast<pthread_mutex_t*>(handle->native);
        handle->native = nullptr;
        return microsal::ok();
    }

    microsal::result osal_mutex_lock(microsal::active_traits::mutex_handle_t* handle, microsal::tick_t t) noexcept
    {
        if (handle_is_null(handle)) [[unlikely]]
        {
            return microsal::error_code::not_initialized;
        }
        auto* m = static_cast<pthread_mutex_t*>(handle->native);
        if (t == microsal::WAIT_FOREVER)
        {
            return microsal::detail::pthread_mutex_status(pthread_mutex_lock(m));
        }
        if (t == microsal::NO_WAIT)
        {
            return microsal::detail::pthread_mutex_status(pthread_mutex_trylock(m));
        }
        const int immediate = pthread_mutex_trylock(m);
        if (immediate != EBUSY)
        {
            return microsal::detail::pthread_mutex_status(immediate);
        }
        const struct timespec abs = ms_to_abs_timespec(t);
        return microsal::detail::pthread_mutex_status(pthread_mutex_clocklock(m, CLOCK_MONOTONIC, &abs));
    }

    microsal::result osal_mutex_try_lock(microsal::active_traits::mutex_handle_t* h) noexcept
    {
        return osal_mutex_lock(h, microsal::NO_WAIT);
    }

    microsal::result osal_mutex_unlock(microsal::active_traits::mutex_handle_t* handle) noexcept
    {
        if (handle_is_null(handle)) [[unlikely]]
        {
            return microsal::error_code::not_initialized;
        }
        return (pthread_mutex_unlock(static_cast<pthread_mutex_t*>(handle->native)) == 0)
                   ? microsal::ok()
                   : microsal::error_code::not_owner;
    }

#include "../common/posix/posix_bounded_semaphore.inl"

    microsal::result osal_semaphore_create(microsal::active_traits::semaphore_handle_t* handle, unsigned initial_count,
                                           unsigned max_count) noexcept
    {
        if (handle == nullptr || max_count == 0U || initial_count > max_count)
        {
            return microsal::error_code::invalid_argument;
        }
        auto* s = new (std::nothrow) posix_bounded_semaphore;
        if (s == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }
        if (sem_init(&s->sem, 0, initial_count) != 0)
        {
            delete s;
            return microsal::error_code::out_of_resources;
        }
        s->count.store(initial_count, std::memory_order_relaxed);
        s->maximum     = max_count;
        handle->native = s;
        return microsal::ok();
    }

    microsal::result osal_semaphore_destroy(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        if (handle_is_null(handle)) [[unlikely]]
        {
            return microsal::ok();
        }
        if (sem_destroy(&static_cast<posix_bounded_semaphore*>(handle->native)->sem) != 0)
        {
            if (errno == EBUSY)
            {
                return microsal::error_code::would_block;
            }
            return errno == EINVAL ? microsal::error_code::invalid_argument : microsal::error_code::unknown;
        }
        delete static_cast<posix_bounded_semaphore*>(handle->native);
        handle->native = nullptr;
        return microsal::ok();
    }

    microsal::result osal_semaphore_give(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        if (handle_is_null(handle)) [[unlikely]]
        {
            return microsal::error_code::not_initialized;
        }
        return bounded_sem_post(static_cast<posix_bounded_semaphore*>(handle->native));
    }

    microsal::result osal_semaphore_give_isr(microsal::active_traits::semaphore_handle_t* h) noexcept
    {
        return osal_semaphore_give(h);
    }

    // Uses sem_wait() (forever), sem_trywait() (NO_WAIT), or
    // GNU sem_clockwait(CLOCK_MONOTONIC) (timed).
    microsal::result osal_semaphore_take(microsal::active_traits::semaphore_handle_t* handle,
                                         microsal::tick_t                             t) noexcept
    {
        if (handle_is_null(handle)) [[unlikely]]
        {
            return microsal::error_code::not_initialized;
        }
        auto* s = static_cast<posix_bounded_semaphore*>(handle->native);
        if (t == microsal::WAIT_FOREVER)
        {
            int rc{-1};
            while (true)
            {
                rc = bounded_sem_complete(s, sem_wait(&s->sem));
                if ((rc != -1) || (errno != EINTR))
                {
                    break;
                }
            }
            if (rc == 0)
            {
                return microsal::ok();
            }
            return errno == EINVAL ? microsal::error_code::invalid_argument : microsal::error_code::unknown;
        }
        if (t == microsal::NO_WAIT)
        {
            return bounded_sem_poll(s);
        }
        if (bounded_sem_complete(s, sem_trywait(&s->sem)) == 0)
        {
            return microsal::ok();
        }
        if (errno != EAGAIN && errno != EINTR)
        {
            return errno == EINVAL ? microsal::error_code::invalid_argument : microsal::error_code::unknown;
        }
        const struct timespec abs = ms_to_abs_timespec(t);
        int                   rc{0};
        do
        {
            rc = bounded_sem_complete(s, sem_clockwait(&s->sem, CLOCK_MONOTONIC, &abs));
        } while (rc == -1 && errno == EINTR);
        if (rc == 0)
        {
            return microsal::ok();
        }
        if (errno == ETIMEDOUT)
        {
            return microsal::error_code::timeout;
        }
        return errno == EINVAL ? microsal::error_code::invalid_argument : microsal::error_code::unknown;
    }

    microsal::result osal_semaphore_try_take(microsal::active_traits::semaphore_handle_t* h) noexcept
    {
        return osal_semaphore_take(h, microsal::NO_WAIT);
    }

    // Internal mutex and condvars use CLOCK_MONOTONIC for timed waits.
    microsal::result osal_queue_create(microsal::active_traits::queue_handle_t* handle, void* buf, std::size_t item_sz,
                                       std::size_t cap) noexcept
    {
        if (handle == nullptr || buf == nullptr || item_sz == 0U || cap == 0U)
        {
            return microsal::error_code::invalid_argument;
        }
        if (handle->native != nullptr)
        {
            return microsal::error_code::already_exists;
        }
        auto* q = new (std::nothrow) linux_queue_obj{};
        if (q == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }
        if (!q->lifetime.init(q->mutex, q->not_full, q->not_empty))
        {
            delete q;
            return microsal::error_code::out_of_resources;
        }
        q->buf       = static_cast<std::uint8_t*>(buf);
        q->item_size = item_sz;
        q->capacity  = cap;
        q->head = q->tail = q->count = 0;
        handle->native               = q;
        return microsal::ok();
    }

    microsal::result osal_queue_destroy(microsal::active_traits::queue_handle_t* handle) noexcept
    {
        if (handle_is_null(handle)) [[unlikely]]
        {
            return microsal::ok();
        }
        auto* q = static_cast<linux_queue_obj*>(handle->native);
        if (!q->lifetime.release(q->mutex, q->not_full, q->not_empty))
        {
            return microsal::error_code::unknown;
        }
        delete q;
        handle->native = nullptr;
        return microsal::ok();
    }

    microsal::result osal_queue_send(microsal::active_traits::queue_handle_t* handle, const void* item,
                                     microsal::tick_t t) noexcept
    {
        if (handle_is_null(handle)) [[unlikely]]
        {
            return microsal::error_code::not_initialized;
        }
        auto* q = static_cast<linux_queue_obj*>(handle->native);
        if (const auto status = queue_wait(*q, true, t); !status.ok())
        {
            return status;
        }
        std::memcpy(q->buf + q->tail * q->item_size, item, q->item_size);
        if (++q->tail == q->capacity)
        {
            q->tail = 0U;
        }
        q->count++;
        if (q->sleepers != 0U)
        {
            pthread_cond_signal(&q->not_empty);
        }
        pthread_mutex_unlock(&q->mutex);
        return microsal::ok();
    }

    microsal::result osal_queue_send_isr(microsal::active_traits::queue_handle_t* h, const void* i) noexcept
    {
        return osal_queue_send(h, i, microsal::NO_WAIT);
    }

    microsal::result osal_queue_receive(microsal::active_traits::queue_handle_t* handle, void* item,
                                        microsal::tick_t t) noexcept
    {
        if (handle_is_null(handle)) [[unlikely]]
        {
            return microsal::error_code::not_initialized;
        }
        auto* q = static_cast<linux_queue_obj*>(handle->native);
        if (const auto status = queue_wait(*q, false, t); !status.ok())
        {
            return status;
        }
        std::memcpy(item, q->buf + q->head * q->item_size, q->item_size);
        if (++q->head == q->capacity)
        {
            q->head = 0U;
        }
        q->count--;
        if (q->sleepers != 0U)
        {
            pthread_cond_signal(&q->not_full);
        }
        pthread_mutex_unlock(&q->mutex);
        return microsal::ok();
    }

    microsal::result osal_queue_receive_isr(microsal::active_traits::queue_handle_t* h, void* i) noexcept
    {
        return osal_queue_receive(h, i, microsal::NO_WAIT);
    }

    microsal::result osal_queue_peek(microsal::active_traits::queue_handle_t* handle, void* item,
                                     microsal::tick_t) noexcept
    {
        if (handle_is_null(handle)) [[unlikely]]
        {
            return microsal::error_code::not_initialized;
        }
        auto* q = static_cast<linux_queue_obj*>(handle->native);
        if (const auto status = queue_wait(*q, false, microsal::NO_WAIT); !status.ok())
        {
            return status;
        }
        std::memcpy(item, q->buf + q->head * q->item_size, q->item_size);
        pthread_mutex_unlock(&q->mutex);
        return microsal::ok();
    }

    std::size_t osal_queue_count(const microsal::active_traits::queue_handle_t* h) noexcept
    {
        if (handle_is_null(h)) [[unlikely]]
        {
            return 0U;
        }
        const auto* q = static_cast<const linux_queue_obj*>(h->native);
        pthread_mutex_lock(&q->mutex);
        const std::size_t n = q->count;
        pthread_mutex_unlock(&q->mutex);
        return n;
    }

    std::size_t osal_queue_free(const microsal::active_traits::queue_handle_t* h) noexcept
    {
        if (handle_is_null(h)) [[unlikely]]
        {
            return 0U;
        }
        const auto* q = static_cast<const linux_queue_obj*>(h->native);
        pthread_mutex_lock(&q->mutex);
        const std::size_t n = q->capacity - q->count;
        pthread_mutex_unlock(&q->mutex);
        return n;
    }

    // ---------------------------------------------------------------------------
    // Timer (timerfd + background pthread)
    // ---------------------------------------------------------------------------

    // The watcher thread is spawned lazily on the first osal_timer_start() call.
    microsal::result osal_timer_create(microsal::active_traits::timer_handle_t* handle, const char* /*name*/,
                                       osal_timer_callback_t cb, void* arg, microsal::tick_t period_ticks,
                                       bool auto_reload) noexcept
    {
        if (handle == nullptr || cb == nullptr || period_ticks == 0U)
        {
            return microsal::error_code::invalid_argument;
        }
        if (handle->native != nullptr)
        {
            return microsal::error_code::already_exists;
        }
        auto* ctx = new (std::nothrow) linux_timer_ctx{};
        if (ctx == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }
        ctx->fn          = cb;
        ctx->arg         = arg;
        ctx->auto_reload = auto_reload;
        ctx->running.store(false, std::memory_order_relaxed);
        ctx->release_from_watcher.store(false, std::memory_order_relaxed);
        ctx->watcher_started = false;

        ctx->timerfd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
        if (ctx->timerfd < 0)
        {
            delete ctx;
            return microsal::error_code::out_of_resources;
        }

        ctx->shutdown_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
        if (ctx->shutdown_fd < 0)
        {
            close(ctx->timerfd);
            delete ctx;
            return microsal::error_code::out_of_resources;
        }

        const auto sec         = static_cast<time_t>(period_ticks / 1000U);
        const auto nanoseconds = static_cast<std::int64_t>(period_ticks % 1000U) * kNanosecondsPerMillisecond;
        const auto nsec        = static_cast<decltype(timespec{}.tv_nsec)>(nanoseconds);
        ctx->spec.it_value     = {sec, nsec};
        ctx->spec.it_interval  = auto_reload ? timespec{sec, nsec} : timespec{0, 0};

        handle->native = static_cast<void*>(ctx);
        return microsal::ok();
    }

    microsal::result osal_timer_start(microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle_is_null(handle)) [[unlikely]]
        {
            return microsal::error_code::not_initialized;
        }
        auto* const ctx = static_cast<linux_timer_ctx*>(handle->native);
        // A first expiration can destroy the timer from its watcher. Snapshot
        // the syscall inputs before publishing the watcher ID to that callback.
        const int  fd   = ctx->timerfd;
        const auto spec = ctx->spec;
        if (!ctx->running.load(std::memory_order_acquire))
        {
            if (ctx->watcher_started)
            {
                return microsal::error_code::not_supported;
            }
            ctx->running.store(true, std::memory_order_release);
            if (pthread_create(&ctx->watcher, nullptr, linux_timer_watcher, ctx) != 0)
            {
                ctx->running.store(false, std::memory_order_release);
                return microsal::error_code::out_of_resources;
            }
            ctx->watcher_started.store(true, std::memory_order_release);
        }
        return (timerfd_settime(fd, 0, &spec, nullptr) == 0) ? microsal::ok() : microsal::error_code::unknown;
    }

    microsal::result osal_timer_stop(microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle_is_null(handle)) [[unlikely]]
        {
            return microsal::error_code::not_initialized;
        }
        auto* const ctx = static_cast<linux_timer_ctx*>(handle->native);
        struct itimerspec dis
        {
        };
        return timerfd_settime(ctx->timerfd, 0, &dis, nullptr) == 0 ? microsal::ok() : microsal::error_code::unknown;
    }

    microsal::result osal_timer_reset(microsal::active_traits::timer_handle_t* h) noexcept
    {
        // timerfd_settime replaces an existing arm and discards unread expirations.
        return osal_timer_start(h);
    }

    microsal::result osal_timer_set_period(microsal::active_traits::timer_handle_t* handle, microsal::tick_t p) noexcept
    {
        if (handle_is_null(handle)) [[unlikely]]
        {
            return microsal::error_code::not_initialized;
        }
        auto* const ctx = static_cast<linux_timer_ctx*>(handle->native);
        if (p == 0U)
        {
            return microsal::error_code::invalid_argument;
        }
        itimerspec current{};
        if (timerfd_gettime(ctx->timerfd, &current) != 0)
        {
            return microsal::error_code::unknown;
        }
        const bool active      = current.it_value.tv_sec != 0 || current.it_value.tv_nsec != 0;
        const auto sec         = static_cast<time_t>(p / 1000U);
        const auto nanoseconds = static_cast<std::int64_t>(p % 1000U) * kNanosecondsPerMillisecond;
        const auto nsec        = static_cast<decltype(timespec{}.tv_nsec)>(nanoseconds);
        ctx->spec.it_value     = {sec, nsec};
        ctx->spec.it_interval  = ctx->auto_reload ? timespec{sec, nsec} : timespec{0, 0};
        return !active || timerfd_settime(ctx->timerfd, 0, &ctx->spec, nullptr) == 0 ? microsal::ok()
                                                                                     : microsal::error_code::unknown;
    }

    microsal::result osal_timer_destroy(microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle_is_null(handle)) [[unlikely]]
        {
            return microsal::ok();
        }
        auto* const            ctx     = static_cast<linux_timer_ctx*>(handle->native);
        const microsal::result stopped = osal_timer_stop(handle);
        if (!stopped.ok())
        {
            return stopped;
        }
        if (ctx->watcher_started)
        {
            ctx->running.store(false, std::memory_order_release);
            // Signal the watcher thread to exit via the shutdown eventfd.
            const std::uint64_t val          = 1U;
            const ssize_t       write_result = write(ctx->shutdown_fd, &val, sizeof(val));
            if (write_result != static_cast<ssize_t>(sizeof(val)) && errno != EAGAIN)
            {
                return microsal::error_code::unknown;
            }
            if (ctx->watcher_started && (pthread_equal(pthread_self(), ctx->watcher) != 0))
            {
                ctx->release_from_watcher.store(true, std::memory_order_release);
                handle->native = nullptr;
                return microsal::ok();
            }
            if (ctx->watcher_started)
            {
                const int status = pthread_join(ctx->watcher, nullptr);
                if (status != 0)
                {
                    return microsal::detail::pthread_mutex_status(status);
                }
            }
        }
        linux_timer_release(ctx);
        handle->native = nullptr;
        return microsal::ok();
    }

    bool osal_timer_is_active(const microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle_is_null(handle)) [[unlikely]]
        {
            return false;
        }
        const auto* ctx = static_cast<const linux_timer_ctx*>(handle->native);
        struct itimerspec cur
        {
        };
        timerfd_gettime(ctx->timerfd, &cur);
        return (cur.it_value.tv_sec != 0 || cur.it_value.tv_nsec != 0);
    }

    // ---------------------------------------------------------------------------
    // Event flags (emulated — shared OSAL mutex + per-waiter semaphores)
    // ---------------------------------------------------------------------------
#include "../common/emulated_event_flags.inl"

    // ---------------------------------------------------------------------------
    // Wait-set (epoll)
    // ---------------------------------------------------------------------------

    microsal::result osal_wait_set_create(microsal::active_traits::wait_set_handle_t* handle) noexcept
    {
        const int epfd = epoll_create1(EPOLL_CLOEXEC);
        if (epfd < 0)
        {
            return microsal::error_code::out_of_resources;
        }
        auto* ws = new (std::nothrow) linux_wait_set_obj{epfd};
        if (ws == nullptr)
        {
            close(epfd);
            return microsal::error_code::out_of_resources;
        }
        handle->native = static_cast<void*>(ws);
        return microsal::ok();
    }

    microsal::result osal_wait_set_destroy(microsal::active_traits::wait_set_handle_t* handle) noexcept
    {
        if (handle_is_null(handle)) [[unlikely]]
        {
            return microsal::ok();
        }
        auto* ws = static_cast<linux_wait_set_obj*>(handle->native);
        close(ws->epfd);
        delete ws;
        handle->native = nullptr;
        return microsal::ok();
    }

    microsal::result osal_wait_set_add(microsal::active_traits::wait_set_handle_t* handle, int fd,
                                       std::uint32_t events) noexcept
    {
        if (handle_is_null(handle)) [[unlikely]]
        {
            return microsal::error_code::not_initialized;
        }
        auto* ws = static_cast<linux_wait_set_obj*>(handle->native);
        struct epoll_event ev
        {
        };
        ev.events  = events;
        ev.data.fd = fd;
        return (epoll_ctl(ws->epfd, EPOLL_CTL_ADD, fd, &ev) == 0) ? microsal::ok()
                                                                  : microsal::error_code::invalid_argument;
    }

    microsal::result osal_wait_set_remove(microsal::active_traits::wait_set_handle_t* handle, int fd) noexcept
    {
        if (handle_is_null(handle)) [[unlikely]]
        {
            return microsal::error_code::not_initialized;
        }
        auto* ws = static_cast<linux_wait_set_obj*>(handle->native);
        return (epoll_ctl(ws->epfd, EPOLL_CTL_DEL, fd, nullptr) == 0) ? microsal::ok()
                                                                      : microsal::error_code::invalid_argument;
    }

    microsal::result osal_wait_set_wait(microsal::active_traits::wait_set_handle_t* handle, int* fds_ready,
                                        std::size_t max_ready, std::size_t* n_ready, microsal::tick_t timeout) noexcept
    {
        if (handle_is_null(handle)) [[unlikely]]
        {
            return microsal::error_code::not_initialized;
        }
        auto* ws = static_cast<linux_wait_set_obj*>(handle->native);
        if (n_ready != nullptr)
        {
            *n_ready = 0U;
        }

        const int to_ms = microsal::detail::backend_timeout_adapter::to_poll_timeout_ms(timeout);

        struct epoll_event events[OSAL_WAIT_SET_MAX_ENTRIES];  // epoll fills the returned prefix.
        const int max = static_cast<int>(max_ready < OSAL_WAIT_SET_MAX_ENTRIES ? max_ready : OSAL_WAIT_SET_MAX_ENTRIES);
        const int rc  = epoll_wait(ws->epfd, events, max, to_ms);
        if (rc < 0)
        {
            return microsal::error_code::unknown;
        }
        if (rc == 0)
        {
            return microsal::error_code::timeout;
        }

        for (int i = 0; i < rc; ++i)
        {
            if (fds_ready != nullptr)
            {
                fds_ready[i] = events[i].data.fd;
            }
        }
        if (n_ready != nullptr)
        {
            *n_ready = static_cast<std::size_t>(rc);
        }
        return microsal::ok();
    }

    // ---------------------------------------------------------------------------
    // Condition variable (native — pthread_cond_t with CLOCK_MONOTONIC)
    // ---------------------------------------------------------------------------
#include "../common/posix/posix_condvar.inl"

    // ---------------------------------------------------------------------------
    // Work queue (emulated — dedicated pthread + ring buffer)
    // ---------------------------------------------------------------------------
#include "../common/posix/posix_pthread_work_queue.inl"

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
