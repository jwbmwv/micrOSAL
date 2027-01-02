// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file emulated_work_queue.inl
/// @brief Portable emulated work-queue implementation.
/// @details Uses the OSAL's own extern "C" primitives (thread, mutex, semaphore)
///          so the same code works on every backend that implements those
///          primitives.  #include this file inside the `extern "C"` block of any
///          backend .cpp that does NOT have a native work-queue API.
///
///          Prerequisites at the point of inclusion:
///          - <microsal/microsal.hpp> already included with the correct OSAL_BACKEND_*
///          - osal_thread_create, osal_mutex_*, osal_semaphore_* already defined
///          - osal_clock_tick_period_us() already defined
///

#pragma once
#include "emulated_support.inl"
#include "work_queue_progress.inl"

#include <microsal/detail/atomic_compat.hpp>

// ---------------------------------------------------------------------------
// Work queue (emulated — OSAL thread + mutex + semaphore + ring buffer)
// ---------------------------------------------------------------------------

#ifndef OSAL_EMULATED_WQ_POOL_SIZE
/// @brief Maximum number of emulated work queues that can exist concurrently.
#define OSAL_EMULATED_WQ_POOL_SIZE 4U
#endif

#ifndef OSAL_EMULATED_WQ_MAX_DEPTH
/// @brief Maximum depth (number of pending items) for a single emulated work queue.
///        The actual depth at creation may be smaller, but cannot exceed this.
#define OSAL_EMULATED_WQ_MAX_DEPTH 32U
#endif

namespace  // anonymous — internal to the including TU
{

using wq_index =
    std::conditional_t<(OSAL_EMULATED_WQ_MAX_DEPTH <= UINT8_MAX), std::uint8_t,
                       std::conditional_t<(OSAL_EMULATED_WQ_MAX_DEPTH <= UINT16_MAX), std::uint16_t, std::size_t>>;

static wq_index emu_wq_advance_index(wq_index index, wq_index capacity) noexcept
{
    ++index;
    return (index == capacity) ? 0U : index;
}

struct emulated_wq_obj
{
    microsal::work_item ring[OSAL_EMULATED_WQ_MAX_DEPTH];  ///< Static ring buffer.
    wq_index            capacity;
    wq_index            head;   ///< Next slot to dequeue from.
    wq_index            tail;   ///< Next slot to enqueue into.
    wq_index            count;  ///< Current number of items.

    microsal::active_traits::thread_handle_t    worker;
    microsal::active_traits::mutex_handle_t     mtx;
    microsal::active_traits::semaphore_handle_t not_empty;  ///< Binary wake token.
    microsal::active_traits::condvar_handle_t   flush_cv;   ///< Broadcast when execution advances.

    unsigned            flush_distance{};
    work_queue_progress progress;
    bool                awake;  ///< A wake token is outstanding or the worker is draining.
    bool                stop;   ///< Destroy requested, protected by mtx.
};

static emulated_wq_obj emu_wq_pool[OSAL_EMULATED_WQ_POOL_SIZE]{};
static emu_slot_pool<emu_wq_pool, microsal::diagnostic_resource::emulated_work_queue> emu_wq_slots;

// The queue mutex serializes the transition to idle with every producer.
static microsal::result emu_wq_wake(emulated_wq_obj* wq) noexcept
{
    if (wq->awake)
    {
        return microsal::ok();
    }
    const auto status = osal_semaphore_give(&wq->not_empty);
    wq->awake         = status.ok();
    return status;
}

/// Worker thread entry — dequeue items and execute them.
static void wq_worker_entry(void* arg) noexcept
{
    auto* wq = static_cast<emulated_wq_obj*>(arg);

    for (;;)
    {
        microsal::detail::require_sync("worker wake wait", [&]() noexcept
                                       { return osal_semaphore_take(&wq->not_empty, microsal::WAIT_FOREVER); });
        microsal::detail::require_sync("worker guard acquisition",
                                       [&]() noexcept { return osal_mutex_lock(&wq->mtx, microsal::WAIT_FOREVER); });
        // Take only the next item so cancellation can still retire the suffix.
        while (wq->count != 0U)
        {
            const auto entry = wq->ring[wq->head];
            wq->head         = emu_wq_advance_index(wq->head, wq->capacity);
            --wq->count;
            microsal::detail::require_ownership(osal_mutex_unlock(&wq->mtx));
            entry.func(entry.arg);
            microsal::detail::require_sync("worker guard acquisition", [&]() noexcept
                                           { return osal_mutex_lock(&wq->mtx, microsal::WAIT_FOREVER); });
            if (wq->progress.complete(wq->count, wq->flush_distance))
            {
                microsal::detail::require_sync("worker flush broadcast",
                                               [&]() noexcept { return osal_condvar_notify_all(&wq->flush_cv); });
            }
        }
        const bool stop = wq->stop;
        wq->awake       = false;
        microsal::detail::require_ownership(osal_mutex_unlock(&wq->mtx));
        if (stop)
        {
            return;
        }
    }
}

}  // anonymous namespace

// --- public extern "C" functions -------------------------------------------

// Spawns a worker thread that dequeues and executes submitted work items
// in FIFO order.  The ring buffer capacity is capped at `OSAL_EMULATED_WQ_MAX_DEPTH`.
microsal::result osal_work_queue_create(microsal::active_traits::work_queue_handle_t* handle, void* stack,
                                        std::size_t stack_bytes, std::size_t depth, const char* name) noexcept
{
    if (!handle || depth == 0U) [[unlikely]]
    {
        return microsal::error_code::invalid_argument;
    }
    if (handle->native)
    {
        return microsal::error_code::already_exists;
    }

#ifdef OSAL_WQ_NO_JOIN
    return microsal::error_code::not_supported;
#endif
    auto* wq = emu_wq_slots.acquire();
    if (!wq)
    {
        return microsal::error_code::out_of_resources;
    }

    if (depth > OSAL_EMULATED_WQ_MAX_DEPTH) [[unlikely]]
    {
        emu_wq_slots.release(wq);
        return microsal::error_code::invalid_argument;
    }

    wq->capacity       = static_cast<wq_index>(depth);
    wq->awake          = false;
    wq->flush_distance = 0U;
    wq->head           = 0U;
    wq->tail           = 0U;
    wq->count          = 0U;
    wq->progress       = {};
    wq->stop           = false;

    if (!osal_mutex_create(&wq->mtx, false).ok())
    {
        emu_wq_slots.release(wq);
        return microsal::error_code::out_of_resources;
    }

    if (!osal_semaphore_create(&wq->not_empty, 0U, 1U).ok())
    {
        microsal::detail::report_unchecked_failure("creation rollback", osal_mutex_destroy(&wq->mtx));
        emu_wq_slots.release(wq);
        return microsal::error_code::out_of_resources;
    }

    if (!osal_condvar_create(&wq->flush_cv).ok())
    {
        microsal::detail::report_unchecked_failure("creation rollback", osal_semaphore_destroy(&wq->not_empty));
        microsal::detail::report_unchecked_failure("creation rollback", osal_mutex_destroy(&wq->mtx));
        emu_wq_slots.release(wq);
        return microsal::error_code::out_of_resources;
    }

    if (!osal_thread_create(&wq->worker, wq_worker_entry, static_cast<void*>(wq), microsal::PRIORITY_NORMAL,
                            microsal::AFFINITY_ANY, stack, static_cast<microsal::stack_size_t>(stack_bytes), name)
             .ok())
    {
        microsal::detail::report_unchecked_failure("creation rollback", osal_condvar_destroy(&wq->flush_cv));
        microsal::detail::report_unchecked_failure("creation rollback", osal_semaphore_destroy(&wq->not_empty));
        microsal::detail::report_unchecked_failure("creation rollback", osal_mutex_destroy(&wq->mtx));
        emu_wq_slots.release(wq);
        return microsal::error_code::out_of_resources;
    }

    handle->native = static_cast<void*>(wq);
    return microsal::ok();
}

// Signals the worker thread to stop (after draining remaining items),
// joins it, and releases all resources.
microsal::result osal_work_queue_destroy(microsal::active_traits::work_queue_handle_t* handle) noexcept
{
    if (!handle || !handle->native) [[unlikely]]
    {
        return microsal::ok();
    }
    auto* wq = static_cast<emulated_wq_obj*>(handle->native);

#if !defined(OSAL_WQ_NO_JOIN)
    if (wq->worker.native && worker_is_current(&wq->worker))
    {
        return microsal::error_code::not_supported;
    }
#endif
    if (wq->worker.native)
    {
        if (auto status = osal_mutex_lock(&wq->mtx, microsal::WAIT_FOREVER); !status.ok())
        {
            return status;
        }
        if (!wq->stop)
        {
            if (auto status = emu_wq_wake(wq); !status.ok())
            {
                microsal::detail::require_ownership(osal_mutex_unlock(&wq->mtx));
                return status;
            }
            wq->stop = true;
        }
        microsal::detail::require_ownership(osal_mutex_unlock(&wq->mtx));
        if (auto status = osal_thread_join(&wq->worker, microsal::WAIT_FOREVER); !status.ok())
        {
            return status;
        }
    }

    if (wq->flush_cv.native)
    {
        if (auto status = osal_condvar_destroy(&wq->flush_cv); !status.ok())
        {
            return status;
        }
    }
    if (wq->not_empty.native)
    {
        if (auto status = osal_semaphore_destroy(&wq->not_empty); !status.ok())
        {
            return status;
        }
    }
    if (wq->mtx.native)
    {
        if (auto status = osal_mutex_destroy(&wq->mtx); !status.ok())
        {
            return status;
        }
    }
    emu_wq_slots.release(wq);
    handle->native = nullptr;
    return microsal::ok();
}

microsal::result osal_work_queue_submit(microsal::active_traits::work_queue_handle_t* handle, osal_work_func_t func,
                                        void* arg) noexcept
{
    if (!handle || !handle->native) [[unlikely]]
    {
        return microsal::error_code::not_initialized;
    }
    if (!func) [[unlikely]]
    {
        return microsal::error_code::invalid_argument;
    }
    auto* wq = static_cast<emulated_wq_obj*>(handle->native);

    if (auto status = osal_mutex_lock(&wq->mtx, microsal::WAIT_FOREVER); !status.ok())
    {
        return status;
    }
    const emu_scoped_unlock release{wq->mtx};
    if (wq->stop)
    {
        return microsal::error_code::not_initialized;
    }
    if (wq->count >= wq->capacity)
    {
        return microsal::error_code::overflow;
    }
    // The worker must acquire mtx before inspecting the ring.
    if (auto status = emu_wq_wake(wq); !status.ok())
    {
        return status;
    }
    ++wq->progress.submitted;
    wq->ring[wq->tail] = microsal::work_item{func, arg};
    wq->tail           = emu_wq_advance_index(wq->tail, wq->capacity);
    ++wq->count;
    return microsal::ok();
}

// The emulated work queue uses a mutex internally, which is not ISR-safe.
// Always returns `error_code::not_supported`.
microsal::result osal_work_queue_submit_from_isr(microsal::active_traits::work_queue_handle_t* /*handle*/,
                                                 osal_work_func_t /*func*/, void* /*arg*/) noexcept
{
    return microsal::error_code::not_supported;
}

// Cancelled work retires after any already-running callback returns.
microsal::result osal_work_queue_flush(microsal::active_traits::work_queue_handle_t* handle,
                                       microsal::tick_t                              timeout) noexcept
{
    if (!handle || !handle->native) [[unlikely]]
    {
        return microsal::error_code::not_initialized;
    }
    auto* wq = static_cast<emulated_wq_obj*>(handle->native);
#if !defined(OSAL_WQ_NO_JOIN)
    if (wq->worker.native && worker_is_current(&wq->worker))
    {
        return microsal::error_code::not_supported;
    }
#endif
    const emu_deadline deadline{timeout};

    if (const auto locked = osal_mutex_lock(&wq->mtx, timeout); !locked.ok())
    {
        return locked;
    }
    const emu_scoped_unlock release{wq->mtx};
    const auto              target = wq->progress.submitted;
    while (!wq->progress.reached(target))
    {
        const auto remaining = deadline.remaining();
        if (remaining == microsal::NO_WAIT)
        {
            return microsal::error_code::timeout;
        }

        work_queue_progress::register_flush(wq->flush_distance, target - wq->progress.retired);
        const microsal::result r = osal_condvar_wait(&wq->flush_cv, &wq->mtx, remaining);
        if (!r.ok() && r != microsal::error_code::timeout)
        {
            return r;
        }
    }

    return microsal::ok();
}

// Leave the single wake token with the worker, even if the ring becomes empty.
microsal::result osal_work_queue_cancel_all(microsal::active_traits::work_queue_handle_t* handle) noexcept
{
    if (!handle || !handle->native) [[unlikely]]
    {
        return microsal::error_code::not_initialized;
    }
    auto* wq = static_cast<emulated_wq_obj*>(handle->native);

    if (const auto locked = osal_mutex_lock(&wq->mtx, microsal::WAIT_FOREVER); !locked.ok())
    {
        return locked;
    }
    const emu_scoped_unlock release{wq->mtx};
    if (wq->stop)
    {
        return microsal::error_code::not_initialized;
    }
    const std::size_t drained = wq->count;
    if (wq->progress.cancel(drained) && wq->flush_distance != 0U)
    {
        // Retirement is committed. A sleeping flusher cannot depend on another submission.
        microsal::detail::require_sync("cancel flush broadcast",
                                       [&]() noexcept { return osal_condvar_notify_all(&wq->flush_cv); });
        wq->flush_distance = 0U;
    }
    wq->head  = 0U;
    wq->tail  = 0U;
    wq->count = 0U;

    return microsal::ok();
}

std::size_t osal_work_queue_pending(const microsal::active_traits::work_queue_handle_t* handle) noexcept
{
    if (!handle || !handle->native) [[unlikely]]
    {
        return 0U;
    }
    auto* wq = static_cast<emulated_wq_obj*>(handle->native);
    if (!osal_mutex_lock(&wq->mtx, microsal::WAIT_FOREVER).ok())
    {
        return 0U;
    }
    const emu_scoped_unlock release{wq->mtx};
    const std::size_t       pending = wq->count;
    return pending;
}
