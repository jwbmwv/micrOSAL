// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file zephyr_backend.cpp
/// @brief Zephyr RTOS implementation of all OSAL C-linkage functions
/// @details Maps every osal_* function to the corresponding Zephyr kernel API.
///
///          Minimum required version: Zephyr 3.x+
///          All kernel objects used (k_mutex, k_sem, k_msgq, k_timer,
///          k_event, k_condvar, k_mem_slab) are part of the stable Zephyr
///          kernel API available since 3.0.  The CI tests run against
///          Zephyr 3.7 LTS and 4.5, but no 4.x-only APIs are required.
///
///          Kernel object strategy:
///          - All Zephyr kernel objects (k_mutex, k_sem, k_msgq, k_timer) are
///            allocated statically.  For thread and queue they use the caller-
///            supplied buffers so no heap is required.
///
///          Include requirements (provided by Zephyr build system):
///          - <zephyr/kernel.h>  (brings in all kernel API)
///          - <zephyr/sys/util.h>
#ifndef OSAL_BACKEND_ZEPHYR
#define OSAL_BACKEND_ZEPHYR
#endif
#include <microsal/microsal.hpp>
#include <microsal/detail/atomic_compat.hpp>

#include "../common/priority_mapping.hpp"

#include <zephyr/kernel.h>
#include <zephyr/kernel_structs.h>
#include <zephyr/sys/util.h>
#include <zephyr/version.h>
#include <cassert>
#include <cstring>
#include <cerrno>
#include <limits>

// Standalone builds and unrecognized vendor sources use the version range.
#ifndef OSAL_ZEPHYR_NEEDS_TIMEOUT_RELOCK
#define OSAL_ZEPHYR_NEEDS_TIMEOUT_RELOCK \
    (ZEPHYR_VERSION_CODE >= ZEPHYR_VERSION(4, 3, 99) && ZEPHYR_VERSION_CODE < ZEPHYR_VERSION(4, 4, 99))
#endif

// ---------------------------------------------------------------------------
// Internal helpers
// ---------------------------------------------------------------------------

namespace
{

#if defined(CONFIG_TIMER_HAS_64BIT_CYCLE_COUNTER) && (CONFIG_TIMER_HAS_64BIT_CYCLE_COUNTER == 1)
constexpr std::uint64_t kNanosecondsPerSecond = 1'000'000'000ULL;

[[nodiscard]] std::int64_t zephyr_cycles_to_nanoseconds(std::uint64_t cycles) noexcept
{
    const std::uint64_t frequency_hz = static_cast<std::uint64_t>(sys_clock_hw_cycles_per_sec());
    if (frequency_hz == 0U)
    {
        return 0;
    }

    const std::uint64_t whole_seconds = cycles / frequency_hz;
    const std::uint64_t remainder     = cycles % frequency_hz;
    if (whole_seconds > (static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) / kNanosecondsPerSecond))
    {
        return std::numeric_limits<std::int64_t>::max();
    }

    const std::uint64_t nanoseconds =
        (whole_seconds * kNanosecondsPerSecond) + ((remainder * kNanosecondsPerSecond) / frequency_hz);
    if (nanoseconds > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
    {
        return std::numeric_limits<std::int64_t>::max();
    }
    return static_cast<std::int64_t>(nanoseconds);
}

[[nodiscard]] std::int64_t zephyr_cycle_resolution_ns() noexcept
{
    const std::uint64_t frequency_hz = static_cast<std::uint64_t>(sys_clock_hw_cycles_per_sec());
    if (frequency_hz == 0U)
    {
        return 0;
    }
    return static_cast<std::int64_t>((kNanosecondsPerSecond + frequency_hz - 1U) / frequency_hz);
}
#endif

[[nodiscard]] microsal::priority_t zephyr_to_osal_priority(int priority) noexcept
{
    // Preemptive Zephyr priorities run from 0 (most urgent) to zmax; cooperative
    // (negative) values clamp to the most urgent preemptive level.
    const int zmax = CONFIG_NUM_PREEMPT_PRIORITIES - 1;
    return microsal::detail::step_to_osal_priority(zmax - priority, zmax);
}

// Zephyr exposes the live CPU mask through k_thread internals when SMP masks are enabled.
#if defined(CONFIG_SCHED_CPU_MASK)
[[nodiscard]] microsal::affinity_t zephyr_thread_affinity_mask(k_tid_t tid) noexcept
{
    using cpu_mask_t          = decltype(tid->base.cpu_mask);
    const cpu_mask_t cpu_mask = tid->base.cpu_mask;
    if (cpu_mask == std::numeric_limits<cpu_mask_t>::max())
    {
        return microsal::AFFINITY_ANY;
    }
    return static_cast<microsal::affinity_t>(cpu_mask);
}
#endif

constexpr int osal_to_zephyr_priority(microsal::priority_t p) noexcept
{
    // Map [0,255] -> [CONFIG_NUM_PREEMPT_PRIORITIES-1, 0]; out-of-range values clamp so
    // they can never select a cooperative (negative) Zephyr priority.
    const int zmax = CONFIG_NUM_PREEMPT_PRIORITIES - 1;  // NOLINT(cppcoreguidelines-init-variables)
    return zmax - microsal::detail::osal_priority_to_step(p, zmax);
}

k_timeout_t to_zephyr_timeout(microsal::tick_t t) noexcept
{
    if (t == microsal::WAIT_FOREVER)
    {
        return K_FOREVER;
    }
    if (t == microsal::NO_WAIT)
    {
        return K_NO_WAIT;
    }
    const auto ticks   = static_cast<std::uint64_t>(t);
    const auto maximum = static_cast<std::uint64_t>(std::numeric_limits<k_ticks_t>::max());
    return K_TICKS(static_cast<k_ticks_t>(ticks > maximum ? maximum : ticks));
}

// k_sem_give() silently saturates. Protect the actual permit count separately
// so concurrent task and ISR producers can detect overflow atomically.
struct zephyr_semaphore
{
    struct k_sem wake
    {
    };
    struct k_spinlock lock
    {
    };
    unsigned count{};
    unsigned max_count{};
};

microsal::result queue_wait_result(int rc) noexcept
{
    switch (rc)
    {
    case 0:
        return microsal::ok();
    case -ENOMSG:
        return microsal::error_code::would_block;
    case -EAGAIN:
        return microsal::error_code::timeout;
    default:
        return microsal::error_code::unknown;
    }
}

}  // namespace

// Accessor macros: Zephyr objects are stored via the handle's native pointer.
#define ZK_MUTEX(h) static_cast<struct k_mutex*>((h)->native)
#define ZK_SEM(h) static_cast<zephyr_semaphore*>((h)->native)
#define ZK_MSGQ(h) static_cast<struct k_msgq*>((h)->native)
#define ZK_TIMER(h) static_cast<struct k_timer*>((h)->native)
#define ZK_THREAD(h) static_cast<struct k_thread*>((h)->native)

#if defined(CONFIG_MICRO_OSAL) && (!defined(CONFIG_MULTITHREADING) || (CONFIG_MULTITHREADING != 1))
#error "MicrOSAL Zephyr backend requires CONFIG_MULTITHREADING=y."
#endif

#if defined(CONFIG_MICRO_OSAL) && (!defined(CONFIG_EVENTS) || (CONFIG_EVENTS != 1))
#error "MicrOSAL Zephyr backend requires CONFIG_EVENTS=y for native event flags."
#endif

// ---------------------------------------------------------------------------
// Static kernel object pools — one entry per concurrent object.
// For production use, adjust the Zephyr Kconfig symbols or override the
// OSAL_ZEPHYR_* macros before compiling this translation unit.
// ---------------------------------------------------------------------------
#ifndef OSAL_ZEPHYR_MAX_MUTEXES
#if defined(CONFIG_MICRO_OSAL_MUTEX_MAX)
#define OSAL_ZEPHYR_MAX_MUTEXES CONFIG_MICRO_OSAL_MUTEX_MAX
#else
#define OSAL_ZEPHYR_MAX_MUTEXES 16
#endif
#endif

#ifndef OSAL_ZEPHYR_MAX_SEMS
#if defined(CONFIG_MICRO_OSAL_SEMAPHORE_MAX)
#define OSAL_ZEPHYR_MAX_SEMS CONFIG_MICRO_OSAL_SEMAPHORE_MAX
#else
#define OSAL_ZEPHYR_MAX_SEMS 16
#endif
#endif

#ifndef OSAL_ZEPHYR_MAX_QUEUES
#if defined(CONFIG_MICRO_OSAL_QUEUE_MAX)
#define OSAL_ZEPHYR_MAX_QUEUES CONFIG_MICRO_OSAL_QUEUE_MAX
#else
#define OSAL_ZEPHYR_MAX_QUEUES 8
#endif
#endif

#ifndef OSAL_ZEPHYR_MAX_TIMERS
#if defined(CONFIG_MICRO_OSAL_TIMER_MAX)
#define OSAL_ZEPHYR_MAX_TIMERS CONFIG_MICRO_OSAL_TIMER_MAX
#else
#define OSAL_ZEPHYR_MAX_TIMERS 8
#endif
#endif

#ifndef OSAL_ZEPHYR_MAX_THREADS
#if defined(CONFIG_MICRO_OSAL_THREAD_MAX)
#define OSAL_ZEPHYR_MAX_THREADS CONFIG_MICRO_OSAL_THREAD_MAX
#else
#define OSAL_ZEPHYR_MAX_THREADS 8
#endif
#endif

#ifndef OSAL_ZEPHYR_MAX_EVENTS
#if defined(CONFIG_MICRO_OSAL_EVENT_FLAGS_MAX)
#define OSAL_ZEPHYR_MAX_EVENTS CONFIG_MICRO_OSAL_EVENT_FLAGS_MAX
#else
#define OSAL_ZEPHYR_MAX_EVENTS 8
#endif
#endif

#ifndef OSAL_ZEPHYR_MAX_CONDVARS
#if defined(CONFIG_MICRO_OSAL_CONDVAR_MAX)
#define OSAL_ZEPHYR_MAX_CONDVARS CONFIG_MICRO_OSAL_CONDVAR_MAX
#else
#define OSAL_ZEPHYR_MAX_CONDVARS 16
#endif
#endif

#ifndef OSAL_ZEPHYR_MAX_WORK_QUEUES
#if defined(CONFIG_MICRO_OSAL_WORK_QUEUE_MAX)
#define OSAL_ZEPHYR_MAX_WORK_QUEUES CONFIG_MICRO_OSAL_WORK_QUEUE_MAX
#else
#define OSAL_ZEPHYR_MAX_WORK_QUEUES 4
#endif
#endif

#ifndef OSAL_ZEPHYR_WQ_MAX_DEPTH
#if defined(CONFIG_MICRO_OSAL_WORK_QUEUE_DEPTH)
#define OSAL_ZEPHYR_WQ_MAX_DEPTH CONFIG_MICRO_OSAL_WORK_QUEUE_DEPTH
#else
#define OSAL_ZEPHYR_WQ_MAX_DEPTH 32
#endif
#endif

static_assert(OSAL_ZEPHYR_MAX_MUTEXES > 0, "OSAL_ZEPHYR_MAX_MUTEXES must be > 0.");
static_assert(OSAL_ZEPHYR_MAX_SEMS > 0, "OSAL_ZEPHYR_MAX_SEMS must be > 0.");
static_assert(OSAL_ZEPHYR_MAX_QUEUES > 0, "OSAL_ZEPHYR_MAX_QUEUES must be > 0.");
static_assert(OSAL_ZEPHYR_MAX_TIMERS > 0, "OSAL_ZEPHYR_MAX_TIMERS must be > 0.");
static_assert(OSAL_ZEPHYR_MAX_THREADS > 0, "OSAL_ZEPHYR_MAX_THREADS must be > 0.");
static_assert(OSAL_ZEPHYR_MAX_EVENTS > 0, "OSAL_ZEPHYR_MAX_EVENTS must be > 0.");
static_assert(OSAL_ZEPHYR_MAX_CONDVARS > 0, "OSAL_ZEPHYR_MAX_CONDVARS must be > 0.");
static_assert(OSAL_ZEPHYR_MAX_WORK_QUEUES > 0, "OSAL_ZEPHYR_MAX_WORK_QUEUES must be > 0.");
static_assert(OSAL_ZEPHYR_WQ_MAX_DEPTH > 0, "OSAL_ZEPHYR_WQ_MAX_DEPTH must be > 0.");

namespace
{

struct k_mutex    zephyr_mutexes[OSAL_ZEPHYR_MAX_MUTEXES];
bool              zephyr_mutex_used[OSAL_ZEPHYR_MAX_MUTEXES];
zephyr_semaphore  zephyr_sems[OSAL_ZEPHYR_MAX_SEMS];
bool              zephyr_sem_used[OSAL_ZEPHYR_MAX_SEMS];
struct k_msgq     zephyr_queues[OSAL_ZEPHYR_MAX_QUEUES];
bool              zephyr_queue_used[OSAL_ZEPHYR_MAX_QUEUES];
struct k_timer    zephyr_timers[OSAL_ZEPHYR_MAX_TIMERS];
bool              zephyr_timer_used[OSAL_ZEPHYR_MAX_TIMERS];
struct k_thread   zephyr_threads[OSAL_ZEPHYR_MAX_THREADS];
bool              zephyr_thread_used[OSAL_ZEPHYR_MAX_THREADS];
struct k_spinlock zephyr_pool_lock;

template<typename T, std::size_t N>
T* acquire_from_pool(T (&pool)[N], bool (&used)[N]) noexcept
{
    const k_spinlock_key_t key = k_spin_lock(&zephyr_pool_lock);
    for (std::size_t i = 0U; i < N; ++i)
    {
        if (!used[i])
        {
            used[i] = true;
            k_spin_unlock(&zephyr_pool_lock, key);
            return &pool[i];
        }
    }
    k_spin_unlock(&zephyr_pool_lock, key);
    return nullptr;
}

template<typename T, std::size_t N>
void release_to_pool(T (&pool)[N], bool (&used)[N], T* p) noexcept
{
    const k_spinlock_key_t key = k_spin_lock(&zephyr_pool_lock);
    for (std::size_t i = 0U; i < N; ++i)
    {
        if (&pool[i] == p)
        {
            used[i] = false;
            k_spin_unlock(&zephyr_pool_lock, key);
            return;
        }
    }
    k_spin_unlock(&zephyr_pool_lock, key);
}

}  // namespace

extern "C"
{
    // ---------------------------------------------------------------------------
    // Clock
    // ---------------------------------------------------------------------------

    std::int64_t osal_clock_monotonic_ms() noexcept
    {
        return static_cast<std::int64_t>(k_uptime_get());
    }

    // Zephyr 3.x does not provide a separate wall-clock API;
    // k_uptime_get() (monotonic uptime) is therefore returned.
    std::int64_t osal_clock_system_ms() noexcept
    {
        // Zephyr 3.x+: no separate wall-clock API; uptime is the best option.
        return static_cast<std::int64_t>(k_uptime_get());
    }

    microsal::tick_t osal_clock_ticks() noexcept
    {
        return static_cast<microsal::tick_t>(k_uptime_ticks());
    }

    // Computed as 1000000 / CONFIG_SYS_CLOCK_TICKS_PER_SEC.
    std::uint32_t osal_clock_tick_period_us() noexcept
    {
        return static_cast<std::uint32_t>(1'000'000U / CONFIG_SYS_CLOCK_TICKS_PER_SEC);
    }

    std::int64_t osal_clock_high_resolution_ns() noexcept
    {
#if defined(CONFIG_TIMER_HAS_64BIT_CYCLE_COUNTER) && (CONFIG_TIMER_HAS_64BIT_CYCLE_COUNTER == 1)
        const std::int64_t ns = zephyr_cycles_to_nanoseconds(k_cycle_get_64());
        if (ns > 0)
        {
            return ns;
        }
#endif
        return osal_clock_monotonic_ms() * 1'000'000LL;
    }

    std::int64_t osal_clock_high_resolution_resolution_ns() noexcept
    {
#if defined(CONFIG_TIMER_HAS_64BIT_CYCLE_COUNTER) && (CONFIG_TIMER_HAS_64BIT_CYCLE_COUNTER == 1)
        const std::int64_t resolution_ns = zephyr_cycle_resolution_ns();
        return (resolution_ns > 0) ? resolution_ns : 1'000'000LL;
#else
        // k_uptime_get() reports whole milliseconds even on sub-millisecond ticks.
        constexpr std::int64_t hz = CONFIG_SYS_CLOCK_TICKS_PER_SEC;
        return hz >= 1'000 ? 1'000'000LL : (1'000'000'000LL + hz - 1) / hz;
#endif
    }

    // ---------------------------------------------------------------------------
    // Thread
    // ---------------------------------------------------------------------------

    // Allocates a k_thread object from the static pool, calls
    // k_thread_create(), optionally names it via k_thread_name_set(),
    // and applies CPU-mask affinity when CONFIG_SCHED_CPU_MASK is enabled.
    microsal::result osal_thread_create(microsal::active_traits::thread_handle_t* handle, void (*entry)(void*),
                                        void* arg, microsal::priority_t priority, microsal::affinity_t affinity,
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
        struct k_thread* t = acquire_from_pool(zephyr_threads, zephyr_thread_used);
        if (t == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }

        const k_tid_t tid = k_thread_create(
            t, static_cast<k_thread_stack_t*>(stack), stack_bytes,
            [](void* a, void* b, void* /*c*/)
            {
                auto fn = reinterpret_cast<void (*)(void*)>(a);
                fn(b);
            },
            reinterpret_cast<void*>(entry), arg, nullptr, osal_to_zephyr_priority(priority), 0, K_NO_WAIT);

        if (tid == nullptr)
        {
            release_to_pool(zephyr_threads, zephyr_thread_used, t);
            return microsal::error_code::out_of_resources;
        }

        if (name != nullptr)
        {
            k_thread_name_set(tid, name);
        }

#if defined(CONFIG_SCHED_CPU_MASK)
        if (affinity != microsal::AFFINITY_ANY)
        {
            k_thread_cpu_mask_clear(tid);
            for (int cpu = 0; cpu < CONFIG_MP_MAX_NUM_CPUS; ++cpu)
            {
                if ((affinity & (1U << static_cast<unsigned>(cpu))) != 0U)
                {
                    k_thread_cpu_mask_enable(tid, cpu);
                }
            }
        }
#else
        (void)affinity;
#endif

        handle->native = static_cast<void*>(t);
        return microsal::ok();
    }

    // Calls k_thread_join() with the converted timeout.  On success
    // the pool slot is released and the handle cleared.
    microsal::result osal_thread_join(microsal::active_traits::thread_handle_t* handle,
                                      microsal::tick_t                          timeout_ticks) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        const int rc = k_thread_join(ZK_THREAD(handle),
                                     to_zephyr_timeout(timeout_ticks));  // NOLINT(cppcoreguidelines-init-variables)
        if (rc == 0)
        {
            release_to_pool(zephyr_threads, zephyr_thread_used, ZK_THREAD(handle));
            handle->native = nullptr;
            return microsal::ok();
        }
        return (rc == -EAGAIN) ? microsal::error_code::timeout : microsal::error_code::unknown;
    }

    // Zephyr has no native detach/reclaim operation for caller-owned TCBs.
    // Keep the handle joinable rather than reusing a live pool slot.
    microsal::result osal_thread_detach(microsal::active_traits::thread_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        return microsal::error_code::not_supported;
    }

    // Calls k_thread_priority_set() after mapping the OSAL priority
    // to the Zephyr preemptive priority range.
    microsal::result osal_thread_set_priority(microsal::active_traits::thread_handle_t* handle,
                                              microsal::priority_t                      priority) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        k_thread_priority_set(ZK_THREAD(handle), osal_to_zephyr_priority(priority));
        return microsal::ok();
    }

    // Uses k_thread_cpu_mask_clear() / k_thread_cpu_mask_enable()
    // when CONFIG_SCHED_CPU_MASK is enabled; returns
    // error_code::not_supported otherwise.
    microsal::result osal_thread_set_affinity(microsal::active_traits::thread_handle_t* handle,
                                              microsal::affinity_t                      affinity) noexcept
    {
#if defined(CONFIG_SCHED_CPU_MASK)
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        k_thread_cpu_mask_clear(ZK_THREAD(handle));
        for (int cpu = 0; cpu < CONFIG_MP_MAX_NUM_CPUS; ++cpu)
        {
            if ((affinity & (1U << static_cast<unsigned>(cpu))) != 0U)
            {
                k_thread_cpu_mask_enable(ZK_THREAD(handle), cpu);
            }
        }
        return microsal::ok();
#else
        (void)handle;
        (void)affinity;
        return microsal::error_code::not_supported;
#endif
    }

    // Calls k_thread_suspend().
    microsal::result osal_thread_suspend(microsal::active_traits::thread_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        k_thread_suspend(ZK_THREAD(handle));
        return microsal::ok();
    }

    // Calls k_thread_resume().
    microsal::result osal_thread_resume(microsal::active_traits::thread_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        k_thread_resume(ZK_THREAD(handle));
        return microsal::ok();
    }

    microsal::result osal_thread_get_id(const microsal::active_traits::thread_handle_t* handle,
                                        microsal::thread_id_t*                          out_id) noexcept
    {
        if (out_id == nullptr)
        {
            return microsal::error_code::invalid_argument;
        }

        k_tid_t tid = k_current_get();
        if (handle != nullptr)
        {
            if (handle->native == nullptr)
            {
                return microsal::error_code::not_initialized;
            }
            tid = ZK_THREAD(handle);
        }

        *out_id = reinterpret_cast<microsal::thread_id_t>(tid);
        return microsal::ok();
    }

    microsal::result osal_thread_get_priority(const microsal::active_traits::thread_handle_t* handle,
                                              microsal::priority_t*                           out_priority) noexcept
    {
        if (out_priority == nullptr)
        {
            return microsal::error_code::invalid_argument;
        }

        k_tid_t tid = k_current_get();
        if (handle != nullptr)
        {
            if (handle->native == nullptr)
            {
                return microsal::error_code::not_initialized;
            }
            tid = ZK_THREAD(handle);
        }

        *out_priority = zephyr_to_osal_priority(k_thread_priority_get(tid));
        return microsal::ok();
    }

    microsal::result osal_thread_get_affinity(const microsal::active_traits::thread_handle_t* handle,
                                              microsal::affinity_t*                           out_affinity) noexcept
    {
#if defined(CONFIG_SCHED_CPU_MASK)
        if (out_affinity == nullptr)
        {
            return microsal::error_code::invalid_argument;
        }

        k_tid_t tid = k_current_get();
        if (handle != nullptr)
        {
            if (handle->native == nullptr)
            {
                return microsal::error_code::not_initialized;
            }
            tid = ZK_THREAD(handle);
        }

        *out_affinity = zephyr_thread_affinity_mask(tid);
        return microsal::ok();
#else
        (void)handle;
        (void)out_affinity;
        return microsal::error_code::not_supported;
#endif
    }

    microsal::result osal_thread_current_cpu(std::uint32_t* out_cpu) noexcept
    {
        if (out_cpu == nullptr)
        {
            return microsal::error_code::invalid_argument;
        }

#if defined(CONFIG_MP_MAX_NUM_CPUS) && (CONFIG_MP_MAX_NUM_CPUS > 1)
        return microsal::error_code::not_supported;
#else
        *out_cpu = 0U;
        return microsal::ok();
#endif
    }

    // Uses k_thread_stack_space_get() for the target thread, or
    // the current thread when handle is null.
    microsal::result osal_thread_stack_low_watermark_bytes(const microsal::active_traits::thread_handle_t* handle,
                                                           std::size_t* out_bytes) noexcept
    {
#if defined(CONFIG_THREAD_STACK_INFO) && (CONFIG_THREAD_STACK_INFO == 1) && defined(CONFIG_INIT_STACKS) && \
    (CONFIG_INIT_STACKS == 1)
        if (out_bytes == nullptr)
        {
            return microsal::error_code::invalid_argument;
        }

        k_tid_t tid = k_current_get();
        if (handle != nullptr)
        {
            if (handle->native == nullptr)
            {
                return microsal::error_code::not_initialized;
            }
            tid = ZK_THREAD(handle);
        }

        std::size_t unused = 0U;
        const int   rc     = k_thread_stack_space_get(tid, &unused);
        if (rc == 0)
        {
            *out_bytes = unused;
            return microsal::ok();
        }
        if (rc == -ENOTSUP)
        {
            return microsal::error_code::not_supported;
        }
        return microsal::error_code::unknown;
#else
        (void)handle;
        if (out_bytes != nullptr)
        {
            *out_bytes = 0U;
        }
        return microsal::error_code::not_supported;
#endif
    }

    // Runtime-stat collection is not enabled in this first Zephyr slice.
    microsal::result osal_thread_execution_time_us(const microsal::active_traits::thread_handle_t* /*handle*/,
                                                   std::int64_t* out_us) noexcept
    {
        if (out_us != nullptr)
        {
            *out_us = 0;
        }
        return microsal::error_code::not_supported;
    }

    // Calls k_yield().
    void osal_thread_yield() noexcept
    {
        k_yield();
    }

    // Calls k_sleep(K_MSEC(ms)).
    void osal_thread_sleep_ms(std::uint32_t ms) noexcept
    {
        k_sleep(K_MSEC(static_cast<int64_t>(ms)));
    }

    // ---------------------------------------------------------------------------
    // Mutex
    // ---------------------------------------------------------------------------

    // Allocates a k_mutex from the static pool and calls k_mutex_init().
    // Zephyr's k_mutex is inherently recursive; the recursive flag is accepted
    // but has no behavioral effect.
    microsal::result osal_mutex_create(microsal::active_traits::mutex_handle_t* handle, bool recursive) noexcept
    {
        // Zephyr k_mutex is inherently recursive.  We just note the mode.
        (void)recursive;
        struct k_mutex* m = acquire_from_pool(zephyr_mutexes, zephyr_mutex_used);
        if (m == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }
        k_mutex_init(m);
        handle->native = static_cast<void*>(m);
        return microsal::ok();
    }

    microsal::result osal_mutex_destroy(microsal::active_traits::mutex_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        release_to_pool(zephyr_mutexes, zephyr_mutex_used, ZK_MUTEX(handle));
        handle->native = nullptr;
        return microsal::ok();
    }

    // Calls k_mutex_lock() using the converted k_timeout_t.
    microsal::result osal_mutex_lock(microsal::active_traits::mutex_handle_t* handle,
                                     microsal::tick_t                         timeout_ticks) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        const int rc = k_mutex_lock(ZK_MUTEX(handle),
                                    to_zephyr_timeout(timeout_ticks));  // NOLINT(cppcoreguidelines-init-variables)
        if (rc == 0)
        {
            return microsal::ok();
        }
        if (rc == -EBUSY)
        {
            return microsal::error_code::would_block;
        }
        if (rc == -EAGAIN)
        {
            return microsal::error_code::timeout;
        }
        return microsal::error_code::unknown;
    }

    // Delegates to osal_mutex_lock() with NO_WAIT.
    microsal::result osal_mutex_try_lock(microsal::active_traits::mutex_handle_t* handle) noexcept
    {
        return osal_mutex_lock(handle, microsal::NO_WAIT);
    }

    // Calls k_mutex_unlock().
    microsal::result osal_mutex_unlock(microsal::active_traits::mutex_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        const int rc = k_mutex_unlock(ZK_MUTEX(handle));
        return (rc == 0) ? microsal::ok() : microsal::error_code::not_owner;
    }

    // ---------------------------------------------------------------------------
    // Semaphore
    // ---------------------------------------------------------------------------

    // Allocates a bounded semaphore wrapper and its binary wakeup semaphore.
    microsal::result osal_semaphore_create(microsal::active_traits::semaphore_handle_t* handle, unsigned initial_count,
                                           unsigned max_count) noexcept
    {
        if (handle == nullptr || max_count == 0U || initial_count > max_count)
        {
            return microsal::error_code::invalid_argument;
        }

        zephyr_semaphore* s = acquire_from_pool(zephyr_sems, zephyr_sem_used);
        if (s == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }

        const int initialized = k_sem_init(&s->wake, 0U, 1U);
        if (initialized != 0)
        {
            release_to_pool(zephyr_sems, zephyr_sem_used, s);
            return microsal::error_code::unknown;
        }

        s->count       = initial_count;
        s->max_count   = max_count;
        handle->native = static_cast<void*>(s);
        return microsal::ok();
    }

    microsal::result osal_semaphore_destroy(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        release_to_pool(zephyr_sems, zephyr_sem_used, ZK_SEM(handle));
        handle->native = nullptr;
        return microsal::ok();
    }

    microsal::result osal_semaphore_give(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto*                  semaphore = ZK_SEM(handle);
        const k_spinlock_key_t key       = k_spin_lock(&semaphore->lock);
        if (semaphore->count >= semaphore->max_count)
        {
            k_spin_unlock(&semaphore->lock, key);
            return microsal::error_code::overflow;
        }
        ++semaphore->count;
        k_spin_unlock(&semaphore->lock, key);

        k_sem_give(&semaphore->wake);
        return microsal::ok();
    }

    // Delegates to osal_semaphore_give() — k_sem_give() is ISR-safe on Zephyr.
    microsal::result osal_semaphore_give_isr(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        return osal_semaphore_give(handle);
    }

    // The native semaphore is a binary wakeup; the protected count is the
    // authoritative permit state, including when several waiters are woken.
    microsal::result osal_semaphore_take(microsal::active_traits::semaphore_handle_t* handle,
                                         microsal::tick_t                             timeout_ticks) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto*      semaphore = ZK_SEM(handle);
        const auto deadline  = sys_timepoint_calc(to_zephyr_timeout(timeout_ticks));
        for (;;)
        {
            const k_spinlock_key_t key = k_spin_lock(&semaphore->lock);
            if (semaphore->count > 0U)
            {
                const bool more = --semaphore->count != 0U;
                k_spin_unlock(&semaphore->lock, key);
                // Several gives can coalesce between a waiter's count check and
                // its native wait. Pass the wake on if another permit is ready.
                if (more)
                {
                    k_sem_give(&semaphore->wake);
                }
                return microsal::ok();
            }
            k_spin_unlock(&semaphore->lock, key);
            if (timeout_ticks == microsal::NO_WAIT)
            {
                return microsal::error_code::would_block;
            }
            const auto remaining = sys_timepoint_timeout(deadline);
            if (K_TIMEOUT_EQ(remaining, K_NO_WAIT))
            {
                return microsal::error_code::timeout;
            }
            const int rc = k_sem_take(&semaphore->wake, remaining);
            if (rc != 0)
            {
                return (rc == -EAGAIN || rc == -EBUSY) ? microsal::result{microsal::error_code::timeout}
                                                       : microsal::result{microsal::error_code::unknown};
            }
        }
    }

    // Delegates to osal_semaphore_take() with NO_WAIT.
    microsal::result osal_semaphore_try_take(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        return osal_semaphore_take(handle, microsal::NO_WAIT);
    }

    // ---------------------------------------------------------------------------
    // Queue (k_msgq)
    // ---------------------------------------------------------------------------

    // Allocates a k_msgq from the static pool and calls k_msgq_init()
    // with the caller-supplied buffer.
    microsal::result osal_queue_create(microsal::active_traits::queue_handle_t* handle, void* buffer,
                                       std::size_t item_size, std::size_t capacity) noexcept
    {
        struct k_msgq* q = acquire_from_pool(zephyr_queues, zephyr_queue_used);
        if (q == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }
        k_msgq_init(q, static_cast<char*>(buffer), item_size, static_cast<uint32_t>(capacity));
        handle->native = static_cast<void*>(q);
        return microsal::ok();
    }

    // Calls k_msgq_purge() to drain the queue, then releases the pool slot.
    microsal::result osal_queue_destroy(microsal::active_traits::queue_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        k_msgq_purge(ZK_MSGQ(handle));
        release_to_pool(zephyr_queues, zephyr_queue_used, ZK_MSGQ(handle));
        handle->native = nullptr;
        return microsal::ok();
    }

    // Calls k_msgq_put() using the converted k_timeout_t.
    microsal::result osal_queue_send(microsal::active_traits::queue_handle_t* handle, const void* item,
                                     microsal::tick_t timeout_ticks) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        const int rc = k_msgq_put(ZK_MSGQ(handle), const_cast<void*>(item),
                                  to_zephyr_timeout(timeout_ticks));  // NOLINT(cppcoreguidelines-init-variables)
        return queue_wait_result(rc);
    }

    // Delegates to osal_queue_send() with NO_WAIT.
    // k_msgq_put() is ISR-safe on Zephyr.
    microsal::result osal_queue_send_isr(microsal::active_traits::queue_handle_t* handle, const void* item) noexcept
    {
        return osal_queue_send(handle, item, microsal::NO_WAIT);
    }

    // Calls k_msgq_get() using the converted k_timeout_t.
    microsal::result osal_queue_receive(microsal::active_traits::queue_handle_t* handle, void* item,
                                        microsal::tick_t timeout_ticks) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        const int rc = k_msgq_get(ZK_MSGQ(handle), item,
                                  to_zephyr_timeout(timeout_ticks));  // NOLINT(cppcoreguidelines-init-variables)
        return queue_wait_result(rc);
    }

    // Delegates to osal_queue_receive() with NO_WAIT.
    microsal::result osal_queue_receive_isr(microsal::active_traits::queue_handle_t* handle, void* item) noexcept
    {
        return osal_queue_receive(handle, item, microsal::NO_WAIT);
    }

    // Calls k_msgq_peek().  The timeout parameter is unused because
    // k_msgq_peek() is non-blocking.
    microsal::result osal_queue_peek(microsal::active_traits::queue_handle_t* handle, void* item,
                                     microsal::tick_t /*timeout_ticks*/) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        const int rc = k_msgq_peek(ZK_MSGQ(handle), item);
        return (rc == 0) ? microsal::ok() : microsal::error_code::would_block;
    }

    // Calls k_msgq_num_used_get().
    std::size_t osal_queue_count(const microsal::active_traits::queue_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return 0U;
        }
        return static_cast<std::size_t>(k_msgq_num_used_get(ZK_MSGQ(handle)));
    }

    // Calls k_msgq_num_free_get().
    std::size_t osal_queue_free(const microsal::active_traits::queue_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return 0U;
        }
        return static_cast<std::size_t>(k_msgq_num_free_get(ZK_MSGQ(handle)));
    }

    // ---------------------------------------------------------------------------
    // Timer
    // ---------------------------------------------------------------------------

    struct zephyr_timer_ctx
    {
        osal_timer_callback_t fn;
        void*                 arg;
        microsal::tick_t      period_ticks;
        bool                  auto_reload;
#if defined(CONFIG_SMP)
        std::atomic_bool ever_started;
#endif
    };
    namespace
    {
    zephyr_timer_ctx timer_ctx[OSAL_ZEPHYR_MAX_TIMERS];
    }  // namespace

    // Allocates a k_timer from the static pool and a zephyr_timer_ctx slot,
    // registers the expiry callback via k_timer_user_data_set(), and calls
    // k_timer_init().  The timer is not started until osal_timer_start() is called.
    microsal::result osal_timer_create(microsal::active_traits::timer_handle_t* handle, const char* /*name*/,
                                       osal_timer_callback_t callback, void* arg, microsal::tick_t period_ticks,
                                       bool auto_reload) noexcept
    {
        assert(handle != nullptr && callback != nullptr);
        struct k_timer* t = acquire_from_pool(zephyr_timers, zephyr_timer_used);
        if (t == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }

        // The timer's reserved pool index also owns its callback context.
        zephyr_timer_ctx* ctx = &timer_ctx[t - zephyr_timers];
        ctx->fn               = callback;
        ctx->arg              = arg;
        ctx->period_ticks     = period_ticks;
        ctx->auto_reload      = auto_reload;
#if defined(CONFIG_SMP)
        ctx->ever_started = false;
#endif

        auto expiry = [](struct k_timer* tmr) noexcept
        {
            auto* c = static_cast<zephyr_timer_ctx*>(k_timer_user_data_get(tmr));
            if (c != nullptr && c->fn != nullptr)
            {
                c->fn(c->arg);
            }
        };

        k_timer_init(t, expiry, nullptr);
        k_timer_user_data_set(t, static_cast<void*>(ctx));

        // Store period in handle so start() can use it.
        handle->native = static_cast<void*>(t);
        return microsal::ok();
    }

    // Calls k_timer_stop(), clears the context callback to mark the slot free,
    // then releases the k_timer pool entry.
    microsal::result osal_timer_destroy(microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        if (k_is_in_isr())
        {
            return microsal::error_code::not_supported;
        }
        auto* ctx = static_cast<zephyr_timer_ctx*>(k_timer_user_data_get(ZK_TIMER(handle)));
#if defined(CONFIG_SMP)
        // Only a never-armed timer is guaranteed not to have a remote expiry in flight.
        if (ctx->ever_started)
        {
            return microsal::error_code::not_supported;
        }
#endif
        const unsigned int key = irq_lock();
        k_timer_stop(ZK_TIMER(handle));
        ctx->fn = nullptr;
        release_to_pool(zephyr_timers, zephyr_timer_used, ZK_TIMER(handle));
        handle->native = nullptr;
        irq_unlock(key);
        return microsal::ok();
    }

    // Reads the period and auto-reload flag from the stored zephyr_timer_ctx and
    // calls k_timer_start().  For one-shot timers the repeat period is K_NO_WAIT.
    microsal::result osal_timer_start(microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto*             ctx      = static_cast<zephyr_timer_ctx*>(k_timer_user_data_get(ZK_TIMER(handle)));
        const k_timeout_t duration = to_zephyr_timeout(ctx->period_ticks);
        const k_timeout_t period   = ctx->auto_reload ? duration : K_NO_WAIT;
#if defined(CONFIG_SMP)
        ctx->ever_started = true;
#endif
        k_timer_start(ZK_TIMER(handle), duration, period);
        return microsal::ok();
    }

    // Calls k_timer_stop().  Has no effect if the timer is already stopped.
    microsal::result osal_timer_stop(microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        k_timer_stop(ZK_TIMER(handle));
        return microsal::ok();
    }

    // Delegates to osal_timer_start(), which calls k_timer_start() with the
    // stored period.
    microsal::result osal_timer_reset(microsal::active_traits::timer_handle_t* handle) noexcept
    {
        return osal_timer_start(handle);
    }

    microsal::result osal_timer_set_period(microsal::active_traits::timer_handle_t* handle,
                                           microsal::tick_t                         new_period_ticks) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        if (new_period_ticks == 0U)
        {
            return microsal::error_code::invalid_argument;
        }
        const unsigned int key        = irq_lock();
        const bool         active     = k_timer_remaining_ticks(ZK_TIMER(handle)) > 0U;
        auto*              ctx        = static_cast<zephyr_timer_ctx*>(k_timer_user_data_get(ZK_TIMER(handle)));
        ctx->period_ticks             = new_period_ticks;
        const microsal::result status = active ? osal_timer_start(handle) : microsal::ok();
        irq_unlock(key);
        return status;
    }

    // Calls k_timer_remaining_get(); a non-zero result indicates an active timer.
    bool osal_timer_is_active(const microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return false;
        }
        return k_timer_remaining_get(ZK_TIMER(handle)) > 0U;
    }

    // ---------------------------------------------------------------------------
    // Event flags (native — Zephyr k_event, requires CONFIG_EVENTS=y)
    // ---------------------------------------------------------------------------

    namespace
    {
    struct k_event zephyr_events[OSAL_ZEPHYR_MAX_EVENTS];
    bool           zephyr_event_used[OSAL_ZEPHYR_MAX_EVENTS];
    }  // namespace

    // Allocates a k_event from the static pool and calls k_event_init().
    // Requires CONFIG_EVENTS=y in the Zephyr build.
    microsal::result osal_event_flags_create(microsal::active_traits::event_flags_handle_t* handle) noexcept
    {
        if (handle == nullptr)
        {
            return microsal::error_code::invalid_argument;
        }
        struct k_event* ev = acquire_from_pool(zephyr_events, zephyr_event_used);
        if (ev == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }
        k_event_init(ev);
        handle->native = static_cast<void*>(ev);
        return microsal::ok();
    }

    microsal::result osal_event_flags_destroy(microsal::active_traits::event_flags_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        auto* ev = static_cast<struct k_event*>(handle->native);
        release_to_pool(zephyr_events, zephyr_event_used, ev);
        handle->native = nullptr;
        return microsal::ok();
    }

    // Calls k_event_post().
    microsal::result osal_event_flags_set(microsal::active_traits::event_flags_handle_t* handle,
                                          microsal::event_bits_t                         bits) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        k_event_post(static_cast<struct k_event*>(handle->native), static_cast<uint32_t>(bits));
        return microsal::ok();
    }

    // Calls k_event_clear().
    microsal::result osal_event_flags_clear(microsal::active_traits::event_flags_handle_t* handle,
                                            microsal::event_bits_t                         bits) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        k_event_clear(static_cast<struct k_event*>(handle->native), static_cast<uint32_t>(bits));
        return microsal::ok();
    }

    // A nonblocking wait samples the flags under the kernel's event lock.
    microsal::event_bits_t osal_event_flags_get(const microsal::active_traits::event_flags_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return 0U;
        }
        return k_event_wait(static_cast<struct k_event*>(handle->native), UINT32_MAX, false, K_NO_WAIT);
    }

}  // extern "C"

namespace
{
microsal::result zephyr_event_wait(microsal::active_traits::event_flags_handle_t* handle,
                                   microsal::event_bits_t wait_bits, microsal::event_bits_t* actual, bool clear_on_exit,
                                   microsal::tick_t timeout, bool all) noexcept
{
    if (actual != nullptr)
    {
        *actual = 0U;
    }
    if (handle == nullptr || handle->native == nullptr)
    {
        return microsal::error_code::not_initialized;
    }
    if (wait_bits == 0U)
    {
        return microsal::error_code::invalid_argument;
    }
    auto*      ev       = static_cast<struct k_event*>(handle->native);
    const auto duration = to_zephyr_timeout(timeout);
    // Zephyr's reset flag clears the entire group BEFORE waiting.
    uint32_t matched{};
#if ZEPHYR_VERSION_CODE >= ZEPHYR_VERSION(4, 3, 0)
    if (clear_on_exit)
    {
        matched = all ? k_event_wait_all_safe(ev, wait_bits, false, duration)
                      : k_event_wait_safe(ev, wait_bits, false, duration);
    }
    else
#endif
    {
        matched = all ? k_event_wait_all(ev, wait_bits, false, duration) : k_event_wait(ev, wait_bits, false, duration);
#if ZEPHYR_VERSION_CODE < ZEPHYR_VERSION(4, 3, 0)
        if (clear_on_exit && matched != 0U)
        {
            k_event_clear(ev, matched);
        }
#endif
    }
    if (matched == 0U)
    {
        return (timeout == microsal::NO_WAIT) ? microsal::error_code::would_block : microsal::error_code::timeout;
    }
    if (actual != nullptr)
    {
        *actual = static_cast<microsal::event_bits_t>(matched);
    }
    return microsal::ok();
}
}  // namespace

extern "C"
{
    microsal::result osal_event_flags_wait_any(microsal::active_traits::event_flags_handle_t* handle,
                                               microsal::event_bits_t wait_bits, microsal::event_bits_t* actual,
                                               bool clear_on_exit, microsal::tick_t timeout) noexcept
    {
        return zephyr_event_wait(handle, wait_bits, actual, clear_on_exit, timeout, false);
    }

    microsal::result osal_event_flags_wait_all(microsal::active_traits::event_flags_handle_t* handle,
                                               microsal::event_bits_t wait_bits, microsal::event_bits_t* actual,
                                               bool clear_on_exit, microsal::tick_t timeout) noexcept
    {
        return zephyr_event_wait(handle, wait_bits, actual, clear_on_exit, timeout, true);
    }

    // Calls k_event_post(), which is ISR-safe on Zephyr.
    microsal::result osal_event_flags_set_isr(microsal::active_traits::event_flags_handle_t* handle,
                                              microsal::event_bits_t                         bits) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        // k_event_post is ISR-safe in Zephyr.
        k_event_post(static_cast<struct k_event*>(handle->native), static_cast<uint32_t>(bits));
        return microsal::ok();
    }

    // ---------------------------------------------------------------------------
    // Wait-set — not natively supported on Zephyr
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
    // Sets *n to 0 if non-null.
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
    // Condition variable (native — k_condvar)
    // ---------------------------------------------------------------------------

    struct zephyr_condvar_obj
    {
        struct k_condvar cv;
    };

    namespace
    {
    zephyr_condvar_obj condvar_pool[OSAL_ZEPHYR_MAX_CONDVARS];
    bool               condvar_used[OSAL_ZEPHYR_MAX_CONDVARS];

    zephyr_condvar_obj* condvar_alloc() noexcept
    {
        return acquire_from_pool(condvar_pool, condvar_used);
    }
    }  // namespace

    // Allocates a zephyr_condvar_obj from the static pool and calls k_condvar_init().
    microsal::result osal_condvar_create(microsal::active_traits::condvar_handle_t* handle) noexcept
    {
        if (handle == nullptr)
        {
            return microsal::error_code::invalid_argument;
        }
        auto* obj = condvar_alloc();
        if (obj == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }
        k_condvar_init(&obj->cv);
        handle->native = obj;
        return microsal::ok();
    }

    microsal::result osal_condvar_destroy(microsal::active_traits::condvar_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        auto* obj = static_cast<zephyr_condvar_obj*>(handle->native);
        release_to_pool(condvar_pool, condvar_used, obj);
        handle->native = nullptr;
        return microsal::ok();
    }

    // Calls k_condvar_wait(), which atomically releases mutex and blocks.
    // On waking (or timeout) the mutex is re-acquired before returning.
    microsal::result osal_condvar_wait(microsal::active_traits::condvar_handle_t* handle,
                                       microsal::active_traits::mutex_handle_t*   mutex,
                                       microsal::tick_t                           timeout) noexcept
    {
        if (handle == nullptr || handle->native == nullptr || mutex == nullptr || mutex->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        if (timeout == microsal::NO_WAIT)
        {
            return microsal::error_code::timeout;
        }
        auto* obj = static_cast<zephyr_condvar_obj*>(handle->native);
        // Zephyr OSAL mutex handle stores a struct k_mutex* directly.
        auto*     mtx = static_cast<struct k_mutex*>(mutex->native);
        const int rc =
            k_condvar_wait(&obj->cv, mtx, to_zephyr_timeout(timeout));  // NOLINT(cppcoreguidelines-init-variables)
        if (rc == 0)
        {
            return microsal::ok();
        }
        if (rc == -EAGAIN || rc == -ETIMEDOUT)
        {
            // 924874baefa dropped ownership on expiry until 5c6c6837cc4.
#if OSAL_ZEPHYR_NEEDS_TIMEOUT_RELOCK && !defined(OSAL_ZEPHYR_CONDVAR_TIMEOUT_RELOCKED)
            if (k_mutex_lock(mtx, K_FOREVER) != 0)
            {
                return microsal::error_code::unknown;
            }
#endif
            return microsal::error_code::timeout;
        }
        return microsal::error_code::unknown;
    }

    // Calls k_condvar_signal().
    microsal::result osal_condvar_notify_one(microsal::active_traits::condvar_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto* obj = static_cast<zephyr_condvar_obj*>(handle->native);
        k_condvar_signal(&obj->cv);
        return microsal::ok();
    }

    // Calls k_condvar_broadcast().
    microsal::result osal_condvar_notify_all(microsal::active_traits::condvar_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto* obj = static_cast<zephyr_condvar_obj*>(handle->native);
        k_condvar_broadcast(&obj->cv);
        return microsal::ok();
    }

    // ---------------------------------------------------------------------------
    // Work queue (native — Zephyr k_work_queue)
    // ---------------------------------------------------------------------------

    struct zephyr_wq_entry
    {
        struct k_work work
        {
        };
        osal_work_func_t        func{};
        void*                   arg{};
        struct zephyr_wq_obj_s* parent{};
        std::atomic_bool        in_use{false};
        std::uint64_t           marker{};
    };

    struct zephyr_wq_obj_s
    {
        struct k_work_q workq
        {
        };
        zephyr_wq_entry entries[OSAL_ZEPHYR_WQ_MAX_DEPTH];
        std::size_t     capacity{};
        struct k_sem flush_sem
        {
        };
        struct k_mutex flush_mutex
        {
        };
        struct k_spinlock lock
        {
        };
        std::uint64_t next_marker{};
        std::uint64_t completed_marker{};
    };

    namespace
    {
    zephyr_wq_obj_s zephyr_wq_pool[OSAL_ZEPHYR_MAX_WORK_QUEUES];
    bool            zephyr_wq_used[OSAL_ZEPHYR_MAX_WORK_QUEUES];

    zephyr_wq_obj_s* zephyr_wq_acquire() noexcept
    {
        return acquire_from_pool(zephyr_wq_pool, zephyr_wq_used);
    }

    void zephyr_wq_release(zephyr_wq_obj_s* p) noexcept
    {
        release_to_pool(zephyr_wq_pool, zephyr_wq_used, p);
    }

    void zephyr_wq_handler(struct k_work* work) noexcept
    {
        auto*            e      = CONTAINER_OF(work, zephyr_wq_entry, work);
        auto*            wq     = e->parent;
        k_spinlock_key_t key    = k_spin_lock(&wq->lock);
        const auto       func   = e->func;
        void* const      arg    = e->arg;
        const auto       marker = e->marker;
        k_spin_unlock(&wq->lock, key);
        if (func != nullptr)
        {
            func(arg);
        }
        key = k_spin_lock(&wq->lock);
        if (marker != 0U)
        {
            wq->completed_marker = marker;
            k_sem_give(&wq->flush_sem);
        }
        e->in_use.store(false, std::memory_order_release);
        k_spin_unlock(&wq->lock, key);
    }
    }  // namespace

    // Allocates a zephyr_wq_obj_s from the static pool, initialises each
    // zephyr_wq_entry with k_work_init(), and starts the queue thread via
    // k_work_queue_start().
    microsal::result osal_work_queue_create(microsal::active_traits::work_queue_handle_t* handle, void* stack,
                                            std::size_t stack_bytes, std::size_t depth, const char* /*name*/) noexcept
    {
        if (handle == nullptr || stack == nullptr || stack_bytes == 0U || depth == 0U)
        {
            return microsal::error_code::invalid_argument;
        }
        auto* wq = zephyr_wq_acquire();
        if (wq == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }
        if (depth > OSAL_ZEPHYR_WQ_MAX_DEPTH)
        {
            zephyr_wq_release(wq);
            return microsal::error_code::invalid_argument;
        }
        wq->capacity         = depth;
        wq->next_marker      = 0U;
        wq->completed_marker = 0U;
        for (std::size_t i = 0U; i < depth; ++i)
        {
            k_work_init(&wq->entries[i].work, zephyr_wq_handler);
            wq->entries[i].parent = wq;
            wq->entries[i].in_use.store(false, std::memory_order_relaxed);
        }
        k_sem_init(&wq->flush_sem, 0, 1);
        k_mutex_init(&wq->flush_mutex);
        k_work_queue_start(&wq->workq, static_cast<k_thread_stack_t*>(stack), stack_bytes,
                           CONFIG_NUM_PREEMPT_PRIORITIES - 1, nullptr);
        handle->native = static_cast<void*>(wq);
        return microsal::ok();
    }

    // Calls k_work_queue_drain() to wait for all pending items,
    // then k_thread_abort() to stop the queue thread, and finally
    // releases the pool slot.  The internal k_work_q is zeroed so the
    // slot can be reused.
    microsal::result osal_work_queue_destroy(microsal::active_traits::work_queue_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        auto* wq = static_cast<zephyr_wq_obj_s*>(handle->native);
        if (k_is_in_isr() || k_current_get() == k_work_queue_thread_get(&wq->workq))
        {
            return microsal::error_code::not_supported;
        }
        // Drain pending work, plug to stop new submissions.
        if (k_work_queue_drain(&wq->workq, true) < 0)
        {
            return microsal::error_code::unknown;
        }
        // Abort the work queue's internal thread so the pool entry can be reused.
        k_thread_abort(k_work_queue_thread_get(&wq->workq));
        // Reset the k_work_q so K_WORK_QUEUE_STARTED_BIT is cleared for reuse.
        (void)std::memset(&wq->workq, 0, sizeof(wq->workq));
        zephyr_wq_release(wq);
        handle->native = nullptr;
        return microsal::ok();
    }

    // Finds a free zephyr_wq_entry slot, populates it, marks it in-use, and
    // calls k_work_submit_to_queue().
    microsal::result osal_work_queue_submit(microsal::active_traits::work_queue_handle_t* handle, osal_work_func_t func,
                                            void* arg) noexcept
    {
        if (handle == nullptr || handle->native == nullptr || func == nullptr)
        {
            return microsal::error_code::invalid_argument;
        }
        auto*                  wq  = static_cast<zephyr_wq_obj_s*>(handle->native);
        const k_spinlock_key_t key = k_spin_lock(&wq->lock);
        for (std::size_t i = 0U; i < wq->capacity; ++i)
        {
            bool expected = false;
            if (wq->entries[i].in_use.compare_exchange_strong(expected, true, std::memory_order_acq_rel,
                                                              std::memory_order_relaxed))
            {
                wq->entries[i].func   = func;
                wq->entries[i].arg    = arg;
                wq->entries[i].marker = 0U;
                const int rc          = k_work_submit_to_queue(&wq->workq, &wq->entries[i].work);
                if (rc < 0)
                {
                    wq->entries[i].in_use.store(false, std::memory_order_release);
                }
                k_spin_unlock(&wq->lock, key);
                return (rc < 0) ? microsal::result{microsal::error_code::unknown} : microsal::ok();
            }
        }
        k_spin_unlock(&wq->lock, key);
        return microsal::error_code::overflow;
    }

    // Delegates to osal_work_queue_submit() — k_work_submit_to_queue() is
    // ISR-safe on Zephyr.
    microsal::result osal_work_queue_submit_from_isr(microsal::active_traits::work_queue_handle_t* handle,
                                                     osal_work_func_t func, void* arg) noexcept
    {
        // k_work_submit_to_queue is ISR-safe on Zephyr.
        return osal_work_queue_submit(handle, func, arg);
    }

    // Serializes flush calls and waits for a uniquely numbered sentinel.
    // Semaphore signals from earlier timed-out calls cannot complete a later flush.
    microsal::result osal_work_queue_flush(microsal::active_traits::work_queue_handle_t* handle,
                                           microsal::tick_t                              timeout) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto* wq = static_cast<zephyr_wq_obj_s*>(handle->native);
        if (k_is_in_isr() || k_current_get() == k_work_queue_thread_get(&wq->workq))
        {
            return microsal::error_code::not_supported;
        }
        const auto deadline = sys_timepoint_calc(to_zephyr_timeout(timeout));
        if (k_mutex_lock(&wq->flush_mutex, sys_timepoint_timeout(deadline)) != 0)
        {
            return microsal::error_code::timeout;
        }
        std::uint64_t    marker = 0U;
        k_spinlock_key_t key    = k_spin_lock(&wq->lock);
        for (std::size_t i = 0U; i < wq->capacity; ++i)
        {
            bool expected = false;
            if (wq->entries[i].in_use.compare_exchange_strong(expected, true, std::memory_order_acq_rel,
                                                              std::memory_order_relaxed))
            {
                wq->entries[i].func   = nullptr;
                wq->entries[i].arg    = nullptr;
                marker                = ++wq->next_marker;
                wq->entries[i].marker = marker;
                if (k_work_submit_to_queue(&wq->workq, &wq->entries[i].work) < 0)
                {
                    wq->entries[i].in_use.store(false, std::memory_order_release);
                    k_spin_unlock(&wq->lock, key);
                    k_mutex_unlock(&wq->flush_mutex);
                    return microsal::error_code::unknown;
                }
                break;
            }
        }
        k_spin_unlock(&wq->lock, key);
        if (marker == 0U)
        {
            k_mutex_unlock(&wq->flush_mutex);
            return microsal::error_code::overflow;
        }
        microsal::result result = microsal::error_code::timeout;
        for (;;)
        {
            key                  = k_spin_lock(&wq->lock);
            const bool completed = wq->completed_marker >= marker;
            k_spin_unlock(&wq->lock, key);
            if (completed)
            {
                result = microsal::ok();
                break;
            }
            if (k_sem_take(&wq->flush_sem, sys_timepoint_timeout(deadline)) != 0)
            {
                break;
            }
        }
        k_mutex_unlock(&wq->flush_mutex);
        return result;
    }

    // Calls k_work_cancel() on every in-use entry, releasing only idle items.
    // Items that are already executing cannot be cancelled.
    microsal::result osal_work_queue_cancel_all(microsal::active_traits::work_queue_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto*                  wq  = static_cast<zephyr_wq_obj_s*>(handle->native);
        const k_spinlock_key_t key = k_spin_lock(&wq->lock);
        for (std::size_t i = 0U; i < wq->capacity; ++i)
        {
            if (wq->entries[i].in_use.load(std::memory_order_acquire) && wq->entries[i].marker == 0U)
            {
                if (k_work_cancel(&wq->entries[i].work) == 0)
                {
                    wq->entries[i].in_use.store(false, std::memory_order_release);
                }
            }
        }
        k_spin_unlock(&wq->lock, key);
        return microsal::ok();
    }

    // Counts zephyr_wq_entry slots where in_use is true.
    std::size_t osal_work_queue_pending(const microsal::active_traits::work_queue_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return 0U;
        }
        const auto* wq = static_cast<const zephyr_wq_obj_s*>(handle->native);
        std::size_t n  = 0U;
        for (std::size_t i = 0U; i < wq->capacity; ++i)
        {
            if (wq->entries[i].in_use.load(std::memory_order_acquire))
            {
                ++n;
            }
        }
        return n;
    }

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
#include "./zephyr_spinlock.inl"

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
        return static_cast<std::uintptr_t>(irq_lock());
    }

    void osal_irq_restore(std::uintptr_t state) noexcept
    {
        irq_unlock(static_cast<unsigned int>(state));
    }

}  // extern "C"
