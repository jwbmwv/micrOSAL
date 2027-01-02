// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file vxworks_backend.cpp
/// @brief VxWorks kernel-mode implementation of all OSAL C-linkage functions
/// @details Maps every osal_* function to the native VxWorks kernel API:
///          - thread   → taskSpawn / taskDelete
///          - mutex    → semMCreate (SEM_Q_PRIORITY | SEM_INVERSION_SAFE)
///          - semaphore→ semCCreate / semBCreate
///          - queue    → msgQCreate / msgQSend / msgQReceive
///          - timer    → wdCreate / wdStart / wdCancel
///          - event_flags → eventSend / eventReceive (VxWorks native events)
///          - wait_set → select() on fd_set (VxWorks I/O system)
///
///          This backend targets VxWorks kernel mode (RTP applications
///          should use the POSIX backend instead).
///
///          Includes required: <vxWorks.h>, <taskLib.h>, <semLib.h>,
///                             <msgQLib.h>, <wdLib.h>, <sysLib.h>,
///                             <eventLib.h>, <tickLib.h>, <selectLib.h>
///          Build macro:       OSAL_BACKEND_VXWORKS
///
#ifndef OSAL_BACKEND_VXWORKS
#define OSAL_BACKEND_VXWORKS
#endif
#include <microsal/microsal.hpp>

#include "../common/priority_mapping.hpp"

#include <vxWorks.h>
#include <objLib.h>
#include <errnoLib.h>
#include <taskLib.h>
#include <semLib.h>
#include <msgQLib.h>
#include <wdLib.h>
#include <sysLib.h>
#include <eventLib.h>
#include <tickLib.h>
#include <selectLib.h>
#include <condVarLib.h>
#include <ctime>
#include <atomic>
#include <cassert>
#include <cstring>
#include <limits>

namespace
{
microsal::result vx_wait_error() noexcept
{
    const int code = errnoGet();
    if (code == S_objLib_OBJ_UNAVAILABLE)
    {
        return microsal::error_code::would_block;
    }
    return code == S_objLib_OBJ_TIMEOUT ? microsal::error_code::timeout : microsal::error_code::unknown;
}

struct vx_sem_slot
{
    std::atomic<bool>     used{};
    std::atomic<SEM_ID>   id{};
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
static_assert(std::atomic<SEM_ID>::is_always_lock_free);
#ifndef OSAL_VX_MAX_SEMS
#define OSAL_VX_MAX_SEMS 64
#endif
vx_sem_slot vx_sems[OSAL_VX_MAX_SEMS];

vx_sem_slot* vx_sem_find(SEM_ID id) noexcept
{
    for (auto& slot : vx_sems)
    {
        if (slot.id.load(std::memory_order_acquire) == id)
        {
            return &slot;
        }
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

constexpr int osal_to_vx_priority(microsal::priority_t p) noexcept
{
    return microsal::PRIORITY_HIGHEST - microsal::detail::clamp_osal_priority(p);
}

int to_vx_ticks(microsal::tick_t t) noexcept
{
    if (t == microsal::WAIT_FOREVER)
    {
        return WAIT_FOREVER;
    }
    if (t == microsal::NO_WAIT)
    {
        return NO_WAIT;
    }
    // OSAL timeouts already use the same tick unit as tickGet().
    return t > static_cast<microsal::tick_t>(std::numeric_limits<int>::max()) ? std::numeric_limits<int>::max()
                                                                              : static_cast<int>(t);
}

// ---------------------------------------------------------------------------
// Timer callback context
// ---------------------------------------------------------------------------
#define OSAL_VX_MAX_TIMERS 16
#define OSAL_VX_MAX_QUEUES 8

struct vx_timer_ctx
{
    osal_timer_callback_t fn{};
    void*                 arg{};
    WDOG_ID               wd{};
    int                   period_ticks{};  ///< 0 = one-shot
    bool                  auto_reload{};
    std::atomic<bool>     used{};
    std::atomic<bool>     ever_started{};
    std::atomic<bool>     active{};
    std::atomic<bool>     callback_gate{};
};
vx_timer_ctx vx_timer_ctxs[OSAL_VX_MAX_TIMERS];

struct vx_queue_slot
{
    MSG_Q_ID          id{};
    std::size_t       item_size{};
    std::size_t       capacity{};
    std::atomic<bool> used{};
};
vx_queue_slot vx_queues[OSAL_VX_MAX_QUEUES];
static_assert(std::atomic<bool>::is_always_lock_free);

vx_queue_slot* vx_queue_acquire() noexcept
{
    for (auto& queue : vx_queues)
    {
        if (!queue.used.exchange(true, std::memory_order_acquire))
        {
            return &queue;
        }
    }
    return nullptr;
}

void vx_queue_release(vx_queue_slot* queue) noexcept
{
    if (queue == nullptr)
    {
        return;
    }

    queue->id        = nullptr;
    queue->item_size = 0U;
    queue->capacity  = 0U;
    queue->used.store(false, std::memory_order_release);
}

void vx_timer_expiry(long ctx_idx) noexcept
{
    auto& ctx = vx_timer_ctxs[ctx_idx];
    if (ctx.callback_gate.exchange(true, std::memory_order_acquire))
    {
        return;
    }
    if (!ctx.active.load(std::memory_order_acquire))
    {
        ctx.callback_gate.store(false, std::memory_order_release);
        return;
    }
    if (!ctx.auto_reload)
    {
        ctx.active.store(false, std::memory_order_release);
    }
    if (ctx.fn != nullptr)
    {
        ctx.fn(ctx.arg);
    }
    if (ctx.auto_reload && ctx.wd != nullptr && ctx.period_ticks > 0)
    {
        wdStart(ctx.wd, ctx.period_ticks, reinterpret_cast<FUNCPTR>(vx_timer_expiry), ctx_idx);
    }
    ctx.callback_gate.store(false, std::memory_order_release);
}

}  // namespace

extern "C"
{
    // ---------------------------------------------------------------------------
    // Clock
    // ---------------------------------------------------------------------------

    std::int64_t osal_clock_monotonic_ms() noexcept
    {
        struct timespec ts
        {
        };
        clock_gettime(CLOCK_MONOTONIC, &ts);
        return static_cast<std::int64_t>(ts.tv_sec) * 1000LL + static_cast<std::int64_t>(ts.tv_nsec) / 1'000'000LL;
    }

    std::int64_t osal_clock_system_ms() noexcept
    {
        struct timespec ts
        {
        };
        clock_gettime(CLOCK_REALTIME, &ts);
        return static_cast<std::int64_t>(ts.tv_sec) * 1000LL + static_cast<std::int64_t>(ts.tv_nsec) / 1'000'000LL;
    }

    // tick64Get() is VxWorks's 64-bit tick count; tickGet() is a ULONG that wraps on 32-bit targets.
    microsal::tick_t osal_clock_ticks() noexcept
    {
        return static_cast<microsal::tick_t>(tick64Get());
    }

    std::uint32_t osal_clock_tick_period_us() noexcept
    {
        const int rate = sysClkRateGet();
        return (rate > 0) ? static_cast<std::uint32_t>(1'000'000U / static_cast<unsigned>(rate)) : 1000U;
    }

    // ---------------------------------------------------------------------------
    // Thread
    // ---------------------------------------------------------------------------

    microsal::result osal_thread_create(microsal::active_traits::thread_handle_t* handle, void (*entry)(void*),
                                        void* arg, microsal::priority_t priority, microsal::affinity_t /*affinity*/,
                                        void* /*stack*/, microsal::stack_size_t stack_bytes, const char* name) noexcept
    {
        if (handle == nullptr || entry == nullptr)
        {
            return microsal::error_code::invalid_argument;
        }
        if (handle->native != nullptr)
        {
            return microsal::error_code::already_exists;
        }
        const int tid = taskSpawn(const_cast<char*>(name != nullptr ? name : "osal"), osal_to_vx_priority(priority), 0,
                                  static_cast<int>(stack_bytes), reinterpret_cast<FUNCPTR>(entry),
                                  reinterpret_cast<_Vx_usr_arg_t>(arg), 0, 0, 0, 0, 0, 0, 0, 0, 0);
        if (tid == ERROR)
        {
            return microsal::error_code::out_of_resources;
        }
        handle->native = reinterpret_cast<void*>(static_cast<intptr_t>(tid));
        return microsal::ok();
    }

    static bool worker_is_current(microsal::active_traits::thread_handle_t* h) noexcept
    {
        return taskIdSelf() == reinterpret_cast<intptr_t>(h->native);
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
        const int tid = static_cast<int>(reinterpret_cast<intptr_t>(handle->native));
        if (taskWait(tid, WAIT_FOREVER) != OK)
        {
            return microsal::error_code::unknown;
        }
        handle->native = nullptr;
        return microsal::ok();
    }

    microsal::result osal_thread_detach(microsal::active_traits::thread_handle_t* handle) noexcept
    {
        if (handle != nullptr)
        {
            handle->native = nullptr;
        }
        return microsal::ok();
    }

    microsal::result osal_thread_set_priority(microsal::active_traits::thread_handle_t* handle,
                                              microsal::priority_t                      priority) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        const int tid = static_cast<int>(reinterpret_cast<intptr_t>(handle->native));
        return (taskPrioritySet(tid, osal_to_vx_priority(priority)) == OK) ? microsal::ok()
                                                                           : microsal::error_code::unknown;
    }

    microsal::result osal_thread_set_affinity(microsal::active_traits::thread_handle_t* /*handle*/,
                                              microsal::affinity_t /*affinity*/) noexcept
    {
        // VxWorks SMP supports taskCpuAffinitySet, but not all configs.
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
        taskDelay(0);
    }

    void osal_thread_sleep_ms(std::uint32_t ms) noexcept
    {
        const int rate  = sysClkRateGet();
        int       ticks = static_cast<int>((static_cast<long long>(ms) * rate) / 1000LL);
        if (ticks <= 0)
        {
            ticks = 1;
        }
        taskDelay(ticks);
    }

    // ---------------------------------------------------------------------------
    // Mutex (semMCreate — priority inheritance + recursive)
    // ---------------------------------------------------------------------------

    microsal::result osal_mutex_create(microsal::active_traits::mutex_handle_t* handle, bool /*recursive*/) noexcept
    {
        // semMCreate with SEM_INVERSION_SAFE enables priority inheritance.
        // SEM_Q_PRIORITY + SEM_DELETE_SAFE + SEM_INVERSION_SAFE.
        SEM_ID sem = semMCreate(SEM_Q_PRIORITY | SEM_INVERSION_SAFE | SEM_DELETE_SAFE);
        if (sem == SEM_ID_NULL)
        {
            return microsal::error_code::out_of_resources;
        }
        handle->native = static_cast<void*>(sem);
        return microsal::ok();
    }

    microsal::result osal_mutex_destroy(microsal::active_traits::mutex_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        if (semDelete(static_cast<SEM_ID>(handle->native)) != OK)
        {
            return microsal::error_code::unknown;
        }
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
        const STATUS rc = semTake(static_cast<SEM_ID>(handle->native), to_vx_ticks(timeout_ticks));
        return (rc == OK) ? microsal::ok() : vx_wait_error();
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
        return (semGive(static_cast<SEM_ID>(handle->native)) == OK) ? microsal::ok() : microsal::error_code::not_owner;
    }

    // ---------------------------------------------------------------------------
    // Semaphore (semCCreate — counting semaphore)
    // ---------------------------------------------------------------------------

    microsal::result osal_semaphore_create(microsal::active_traits::semaphore_handle_t* handle, unsigned initial_count,
                                           unsigned max_count) noexcept
    {
        if (handle == nullptr || max_count == 0U || initial_count > max_count ||
            max_count > static_cast<unsigned>(std::numeric_limits<int>::max()))
        {
            return microsal::error_code::invalid_argument;
        }
        vx_sem_slot* slot = nullptr;
        for (auto& candidate : vx_sems)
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
        SEM_ID sem = semCCreate(SEM_Q_PRIORITY, static_cast<int>(initial_count));
        if (sem == SEM_ID_NULL)
        {
            slot->used.store(false, std::memory_order_release);
            return microsal::error_code::out_of_resources;
        }
        slot->maximum = max_count;
        slot->count.store(initial_count, std::memory_order_relaxed);
        slot->id.store(sem, std::memory_order_release);
        handle->native = static_cast<void*>(sem);
        return microsal::ok();
    }

    microsal::result osal_semaphore_destroy(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        auto* slot = vx_sem_find(static_cast<SEM_ID>(handle->native));
        if (slot == nullptr || semDelete(static_cast<SEM_ID>(handle->native)) != OK)
        {
            return microsal::error_code::unknown;
        }
        slot->id.store(SEM_ID_NULL, std::memory_order_release);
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
        auto* slot = vx_sem_find(static_cast<SEM_ID>(handle->native));
        if (slot == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        const auto reserved = slot->reserve();
        if (!reserved.ok())
        {
            return reserved;
        }
        if (semGive(static_cast<SEM_ID>(handle->native)) != OK)
        {
            slot->count.fetch_sub(1U, std::memory_order_relaxed);
            return microsal::error_code::unknown;
        }
        return microsal::ok();
    }

    microsal::result osal_semaphore_give_isr(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        return osal_semaphore_give(handle);  // semGive is ISR-safe in VxWorks
    }

    microsal::result osal_semaphore_take(microsal::active_traits::semaphore_handle_t* handle,
                                         microsal::tick_t                             timeout_ticks) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        const STATUS rc = semTake(static_cast<SEM_ID>(handle->native), to_vx_ticks(timeout_ticks));
        if (rc == OK)
        {
            vx_sem_find(static_cast<SEM_ID>(handle->native))->count.fetch_sub(1U, std::memory_order_relaxed);
        }
        return (rc == OK) ? microsal::ok() : vx_wait_error();
    }

    microsal::result osal_semaphore_try_take(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        return osal_semaphore_take(handle, microsal::NO_WAIT);
    }

    // ---------------------------------------------------------------------------
    // Queue (msgQCreate)
    // ---------------------------------------------------------------------------

    microsal::result osal_queue_create(microsal::active_traits::queue_handle_t* handle, void* /*buffer*/,
                                       std::size_t item_size, std::size_t capacity) noexcept
    {
        if (handle == nullptr || item_size == 0U || capacity == 0U ||
            item_size > static_cast<std::size_t>(std::numeric_limits<UINT>::max()) ||
            capacity > static_cast<std::size_t>(std::numeric_limits<int>::max()))
        {
            return microsal::error_code::invalid_argument;
        }

        auto* slot = vx_queue_acquire();
        if (slot == nullptr)
        {
            return microsal::error_code::out_of_resources;
        }

        // VxWorks msgQ allocates its native payload storage internally; the
        // wrapper slot keeps the requested item geometry for every operation.
        MSG_Q_ID q = msgQCreate(static_cast<int>(capacity), static_cast<int>(item_size), MSG_Q_FIFO);
        if (q == MSG_Q_ID_NULL)
        {
            vx_queue_release(slot);
            return microsal::error_code::out_of_resources;
        }
        slot->id        = q;
        slot->item_size = item_size;
        slot->capacity  = capacity;
        handle->native  = static_cast<void*>(slot);
        return microsal::ok();
    }

    microsal::result osal_queue_destroy(microsal::active_traits::queue_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        auto* slot = static_cast<vx_queue_slot*>(handle->native);
        (void)msgQDelete(slot->id);
        vx_queue_release(slot);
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
        auto*        slot = static_cast<vx_queue_slot*>(handle->native);
        const STATUS rc   = msgQSend(slot->id, const_cast<char*>(static_cast<const char*>(item)),
                                     static_cast<UINT>(slot->item_size), to_vx_ticks(timeout_ticks), MSG_PRI_NORMAL);
        return (rc == OK) ? microsal::ok() : vx_wait_error();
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
        auto*     slot = static_cast<vx_queue_slot*>(handle->native);
        const int rc   = msgQReceive(slot->id, static_cast<char*>(item), static_cast<UINT>(slot->item_size),
                                     to_vx_ticks(timeout_ticks));
        return (rc != ERROR) ? microsal::ok() : vx_wait_error();
    }

    microsal::result osal_queue_receive_isr(microsal::active_traits::queue_handle_t* handle, void* item) noexcept
    {
        return osal_queue_receive(handle, item, microsal::NO_WAIT);
    }

    microsal::result osal_queue_peek(microsal::active_traits::queue_handle_t* handle, void* /*item*/,
                                     microsal::tick_t /*timeout*/) noexcept
    {
        (void)handle;
        return microsal::error_code::not_supported;  // VxWorks msgQ has no peek
    }

    std::size_t osal_queue_count(const microsal::active_traits::queue_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return 0U;
        }
        const auto* slot  = static_cast<const vx_queue_slot*>(handle->native);
        const int   count = msgQNumMsgs(slot->id);
        return (count > 0) ? static_cast<std::size_t>(count) : 0U;
    }

    std::size_t osal_queue_free(const microsal::active_traits::queue_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return 0U;
        }
        const auto* slot  = static_cast<const vx_queue_slot*>(handle->native);
        const int   count = msgQNumMsgs(slot->id);
        if (count <= 0)
        {
            return slot->capacity;
        }
        const std::size_t used = static_cast<std::size_t>(count);
        return (used >= slot->capacity) ? 0U : (slot->capacity - used);
    }

    // ---------------------------------------------------------------------------
    // Timer (watchdog — wdCreate / wdStart / wdCancel)
    // ---------------------------------------------------------------------------

    microsal::result osal_timer_create(microsal::active_traits::timer_handle_t* handle, const char* /*name*/,
                                       osal_timer_callback_t callback, void* arg, microsal::tick_t period_ticks,
                                       bool auto_reload) noexcept
    {
        if (handle == nullptr || callback == nullptr || period_ticks == 0U || period_ticks == microsal::WAIT_FOREVER ||
            period_ticks > static_cast<microsal::tick_t>(std::numeric_limits<int>::max()))
        {
            return microsal::error_code::invalid_argument;
        }
        if (handle->native != nullptr)
        {
            return microsal::error_code::already_exists;
        }
        // Find a free context slot.
        long idx = -1;
        for (long i = 0; i < OSAL_VX_MAX_TIMERS; ++i)
        {
            if (!vx_timer_ctxs[i].used.exchange(true, std::memory_order_acquire))
            {
                idx = i;
                break;
            }
        }
        if (idx < 0)
        {
            return microsal::error_code::out_of_resources;
        }

        WDOG_ID wd = wdCreate();
        if (wd == nullptr)
        {
            vx_timer_ctxs[idx].used.store(false, std::memory_order_release);
            return microsal::error_code::out_of_resources;
        }

        auto& ctx        = vx_timer_ctxs[idx];
        ctx.fn           = callback;
        ctx.arg          = arg;
        ctx.wd           = wd;
        ctx.auto_reload  = auto_reload;
        ctx.period_ticks = to_vx_ticks(period_ticks);
        ctx.ever_started.store(false, std::memory_order_relaxed);
        ctx.active.store(false, std::memory_order_relaxed);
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
        if (idx >= 0 && idx < OSAL_VX_MAX_TIMERS)
        {
            auto& ctx = vx_timer_ctxs[idx];
            // Watchdog deletion is not a verified SMP callback lifetime barrier.
            if (ctx.ever_started.load(std::memory_order_acquire))
            {
                return microsal::error_code::not_supported;
            }
            if (ctx.wd != nullptr)
            {
                wdCancel(ctx.wd);
                wdDelete(ctx.wd);
            }
            ctx.fn = nullptr;
            ctx.wd = nullptr;
            ctx.used.store(false, std::memory_order_release);
        }
        handle->native = nullptr;
        return microsal::ok();
    }

    microsal::result osal_timer_start(microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        const long idx = static_cast<long>(reinterpret_cast<intptr_t>(handle->native)) - 1;
        if (idx < 0 || idx >= OSAL_VX_MAX_TIMERS || vx_timer_ctxs[idx].wd == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto& ctx = vx_timer_ctxs[idx];
        if (ctx.ever_started.exchange(true, std::memory_order_acq_rel))
        {
            return microsal::error_code::not_supported;
        }
        ctx.active.store(true, std::memory_order_release);
        const STATUS rc = wdStart(ctx.wd, ctx.period_ticks, reinterpret_cast<FUNCPTR>(vx_timer_expiry), idx);
        if (rc != OK)
        {
            ctx.active.store(false, std::memory_order_release);
        }
        return (rc == OK) ? microsal::ok() : microsal::error_code::unknown;
    }

    microsal::result osal_timer_stop(microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        const long idx = static_cast<long>(reinterpret_cast<intptr_t>(handle->native)) - 1;
        if (idx < 0 || idx >= OSAL_VX_MAX_TIMERS || vx_timer_ctxs[idx].wd == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        auto& ctx = vx_timer_ctxs[idx];
        if (ctx.callback_gate.exchange(true, std::memory_order_acquire))
        {
            return microsal::error_code::not_supported;
        }
        ctx.active.store(false, std::memory_order_release);
        const STATUS rc = wdCancel(ctx.wd);
        ctx.callback_gate.store(false, std::memory_order_release);
        if (rc != OK)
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
        if (handle == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        const long idx = static_cast<long>(reinterpret_cast<intptr_t>(handle->native)) - 1;
        if (idx < 0 || idx >= OSAL_VX_MAX_TIMERS)
        {
            return microsal::error_code::not_initialized;
        }
        if (vx_timer_ctxs[idx].active.load(std::memory_order_acquire))
        {
            return microsal::error_code::not_supported;
        }
        if (new_period_ticks == 0U || new_period_ticks == microsal::WAIT_FOREVER ||
            new_period_ticks > static_cast<microsal::tick_t>(std::numeric_limits<int>::max()))
        {
            return microsal::error_code::invalid_argument;
        }
        if (vx_timer_ctxs[idx].callback_gate.exchange(true, std::memory_order_acquire))
        {
            return microsal::error_code::not_supported;
        }
        vx_timer_ctxs[idx].period_ticks = to_vx_ticks(new_period_ticks);
        vx_timer_ctxs[idx].callback_gate.store(false, std::memory_order_release);
        return microsal::ok();
    }

    // Note: A shadow flag tracks explicit start/stop and one-shot expiry.
    bool osal_timer_is_active(const microsal::active_traits::timer_handle_t* handle) noexcept
    {
        if (handle == nullptr)
        {
            return false;
        }
        const long idx = static_cast<long>(reinterpret_cast<intptr_t>(handle->native)) - 1;
        return idx >= 0 && idx < OSAL_VX_MAX_TIMERS && vx_timer_ctxs[idx].active.load(std::memory_order_acquire);
    }

    // ---------------------------------------------------------------------------
    // Event flags (emulated — shared OSAL mutex + per-waiter semaphores)
    // ---------------------------------------------------------------------------
#include "../common/emulated_event_flags.inl"

    // ---------------------------------------------------------------------------
    // Wait-set (select() on VxWorks I/O)
    // ---------------------------------------------------------------------------

    microsal::result osal_wait_set_create(microsal::active_traits::wait_set_handle_t* handle) noexcept
    {
        (void)handle;
        return microsal::error_code::not_supported;
    }
    microsal::result osal_wait_set_destroy(microsal::active_traits::wait_set_handle_t* handle) noexcept
    {
        (void)handle;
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
    // Condition variable (native — VxWorks condVarLib)
    // ---------------------------------------------------------------------------

    microsal::result osal_condvar_create(microsal::active_traits::condvar_handle_t* handle) noexcept
    {
        if (handle == nullptr)
        {
            return microsal::error_code::invalid_argument;
        }
        COND_VAR_ID cv = condVarCreate(0);
        if (cv == NULL)
        {
            return microsal::error_code::out_of_resources;
        }
        handle->native = static_cast<void*>(cv);
        return microsal::ok();
    }

    microsal::result osal_condvar_destroy(microsal::active_traits::condvar_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::ok();
        }
        if (condVarDelete(static_cast<COND_VAR_ID>(handle->native)) != OK)
        {
            return microsal::error_code::unknown;
        }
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
        COND_VAR_ID  cv  = static_cast<COND_VAR_ID>(handle->native);
        SEM_ID       mtx = static_cast<SEM_ID>(mutex->native);
        const STATUS rc  = condVarWait(cv, mtx, to_vx_ticks(timeout));
        return (rc == OK) ? microsal::ok() : microsal::error_code::timeout;
    }

    microsal::result osal_condvar_notify_one(microsal::active_traits::condvar_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        if (condVarSignal(static_cast<COND_VAR_ID>(handle->native)) != OK)
        {
            return microsal::error_code::unknown;
        }
        return microsal::ok();
    }

    microsal::result osal_condvar_notify_all(microsal::active_traits::condvar_handle_t* handle) noexcept
    {
        if (handle == nullptr || handle->native == nullptr)
        {
            return microsal::error_code::not_initialized;
        }
        if (condVarBroadcast(static_cast<COND_VAR_ID>(handle->native)) != OK)
        {
            return microsal::error_code::unknown;
        }
        return microsal::ok();
    }

    // ---------------------------------------------------------------------------
    // Work queue (emulated fallback — TODO: replace with native jobQueueLib)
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
