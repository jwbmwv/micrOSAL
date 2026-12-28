// SPDX-License-Identifier: Apache-2.0
/// @file nuttx_work_queue.inl
/// @brief Native NuttX work queue implementation using work_queue() API.
/// @details Uses NuttX's native work queue system (HPWORK/LPWORK) for deferred
///          work execution.  #include this file inside the `extern "C"` block
///          of nuttx_backend.cpp to replace the emulated work queue.
///
///          NuttX work queue API:
///          - work_queue(int qid, struct work_s *work, worker_t worker, void *arg, clock_t delay)
///          - work_cancel(int qid, struct work_s *work)
///
///          We use LPWORK (low-priority work queue) by default for better
///          responsiveness and to avoid blocking high-priority system tasks.
///
/// @copyright Copyright (c) 2026 James Baldwin. AI-assisted — see NOTICE.

#pragma once

#include <nuttx/wqueue.h>
#include <nuttx/clock.h>

// ---------------------------------------------------------------------------
// Work queue (native — NuttX work_queue() API)
// ---------------------------------------------------------------------------

#ifndef OSAL_NUTTX_MAX_WORK_QUEUES
/// @brief Maximum number of NuttX work queues that can exist concurrently.
#define OSAL_NUTTX_MAX_WORK_QUEUES 4U
#endif

#ifndef OSAL_NUTTX_MAX_WORK_ITEMS
/// @brief Maximum number of pending work items per queue.
#define OSAL_NUTTX_MAX_WORK_ITEMS 32U
#endif

namespace  // anonymous — internal to the including TU
{

struct nuttx_work_queue_obj;
struct nuttx_work_item
{
    nuttx_work_queue_obj* owner;
    bool                  cancelling;
    pthread_t             runner;
    struct work_s         work;       ///< NuttX work structure.
    osal_work_func_t      func;       ///< OSAL work function.
    void*                 arg;        ///< OSAL work argument.
    bool                  pending;    ///< Item is queued.
    bool                  allocated;  ///< Slot is in use.
};

struct nuttx_work_queue_obj
{
    nuttx_work_item items[OSAL_NUTTX_MAX_WORK_ITEMS];
    mutex_t         lock;           ///< Protects item array.
    int             queue_id;       ///< NuttX work queue ID (HPWORK/LPWORK).
    std::size_t     pending_count;  ///< Number of pending items.
    std::size_t     depth;
    bool            valid;  ///< Queue is initialized.
};

static nuttx_work_queue_obj nuttx_wq_pool[OSAL_NUTTX_MAX_WORK_QUEUES];
static std::atomic_bool     nuttx_wq_used[OSAL_NUTTX_MAX_WORK_QUEUES];

static nuttx_work_queue_obj* nuttx_wq_acquire() noexcept
{
    for (std::size_t i = 0U; i < OSAL_NUTTX_MAX_WORK_QUEUES; ++i)
    {
        if (!nuttx_wq_used[i].exchange(true, std::memory_order_acq_rel))
        {
            return &nuttx_wq_pool[i];
        }
    }
    return nullptr;
}

static void nuttx_wq_release(nuttx_work_queue_obj* p) noexcept
{
    for (std::size_t i = 0U; i < OSAL_NUTTX_MAX_WORK_QUEUES; ++i)
    {
        if (&nuttx_wq_pool[i] == p)
        {
            nuttx_wq_used[i].store(false, std::memory_order_release);
            return;
        }
    }
}

static void nuttx_work_trampoline(void* arg) noexcept
{
    auto* item = static_cast<nuttx_work_item*>(arg);
    auto* wq   = item->owner;
    nxmutex_lock(&wq->lock);
    if (item->cancelling)
    {
        nxmutex_unlock(&wq->lock);
        return;
    }
    item->runner  = pthread_self();
    item->pending = false;
    --wq->pending_count;
    nxmutex_unlock(&wq->lock);
    item->func(item->arg);
    nxmutex_lock(&wq->lock);
    item->allocated = false;
    nxmutex_unlock(&wq->lock);
}

}  // anonymous namespace

// Uses NuttX's shared LPWORK queue for execution. The stack
// parameter is ignored as NuttX manages work queue threads internally.
osal::result osal_work_queue_create(osal::active_traits::work_queue_handle_t* handle, void* /*stack*/,
                                    std::size_t /*stack_bytes*/, std::size_t depth, const char* /*name*/) noexcept
{
    if (!handle || depth == 0 || depth > OSAL_NUTTX_MAX_WORK_ITEMS)
    {
        return osal::error_code::invalid_argument;
    }

    if (handle->native)
    {
        return osal::error_code::already_exists;
    }
    auto* wq = nuttx_wq_acquire();
    if (!wq)
    {
        return osal::error_code::out_of_resources;
    }

    // Initialize lock.
    if (nxmutex_init(&wq->lock) < 0)
    {
        nuttx_wq_release(wq);
        return osal::error_code::out_of_resources;
    }

    // Initialize item pool.
    for (auto& item : wq->items)
    {
        item.cancelling = false;
        item.owner      = wq;
        item.func       = nullptr;
        item.arg        = nullptr;
        item.pending    = false;
        item.allocated  = false;
    }

    wq->depth         = depth;
    wq->queue_id      = LPWORK;  // Use low-priority work queue.
    wq->pending_count = 0;
    wq->valid         = true;

    handle->native = wq;
    return osal::ok();
}

// Producers must be quiescent before draining the shared kernel queue.
osal::result osal_work_queue_destroy(osal::active_traits::work_queue_handle_t* handle) noexcept
{
    if (!handle || !handle->native)
    {
        return osal::ok();
    }

    auto* wq = static_cast<nuttx_work_queue_obj*>(handle->native);
    if (!wq->valid)
    {
        return osal::ok();
    }

    if (auto status = osal_work_queue_flush(handle, osal::WAIT_FOREVER); !status.ok())
    {
        return status;
    }
    if (nxmutex_destroy(&wq->lock) < 0)
    {
        return osal::error_code::unknown;
    }
    wq->valid = false;
    nuttx_wq_release(wq);
    handle->native = nullptr;

    return osal::ok();
}

osal::result osal_work_queue_submit(osal::active_traits::work_queue_handle_t* handle, osal_work_func_t func,
                                    void* arg) noexcept
{
    if (!handle || !handle->native || !func)
    {
        return osal::error_code::invalid_argument;
    }

    auto* wq = static_cast<nuttx_work_queue_obj*>(handle->native);
    if (!wq->valid)
    {
        return osal::error_code::not_initialized;
    }

    nxmutex_lock(&wq->lock);

    // Find a free item slot.
    nuttx_work_item* item = nullptr;
    for (std::size_t i = 0; i < wq->depth; ++i)
    {
        auto& it = wq->items[i];
        if (!it.allocated)
        {
            item            = &it;
            item->allocated = true;
            break;
        }
    }

    if (!item)
    {
        nxmutex_unlock(&wq->lock);
        return osal::error_code::out_of_resources;
    }

    // Initialize work item.
    item->func    = func;
    item->arg     = arg;
    item->pending = true;

    // Submit to NuttX work queue (immediate execution, no delay).
    int ret = work_queue(wq->queue_id, &item->work, nuttx_work_trampoline, item, 0);

    if (ret < 0)
    {
        item->allocated = false;
        item->pending   = false;
        nxmutex_unlock(&wq->lock);
        return osal::error_code::out_of_resources;
    }

    ++wq->pending_count;
    nxmutex_unlock(&wq->lock);

    return osal::ok();
}

// Slot bookkeeping takes a task mutex, even though work_queue itself is ISR-safe.
osal::result osal_work_queue_submit_from_isr(osal::active_traits::work_queue_handle_t*, osal_work_func_t,
                                             void*) noexcept
{
    return osal::error_code::not_supported;
}

osal::result osal_work_queue_flush(osal::active_traits::work_queue_handle_t* handle,
                                   osal::tick_t                              timeout_ticks) noexcept
{
    if (!handle || !handle->native)
    {
        return osal::error_code::invalid_argument;
    }

    auto* wq = static_cast<nuttx_work_queue_obj*>(handle->native);
    if (!wq->valid)
    {
        return osal::error_code::not_initialized;
    }

    const auto start = osal_clock_ticks();
    for (;;)
    {
        const int locked = nxmutex_trylock(&wq->lock);
        if (locked == 0)
        {
            bool busy = false;
            for (const auto& item : wq->items)
            {
                if (item.allocated)
                {
                    if (!item.pending && pthread_equal(item.runner, pthread_self()))
                    {
                        nxmutex_unlock(&wq->lock);
                        return osal::error_code::not_supported;
                    }
                    busy = true;
                }
            }
            nxmutex_unlock(&wq->lock);
            if (!busy)
            {
                return osal::ok();
            }
        }
        else if (locked != -EBUSY && locked != -EAGAIN)
        {
            return osal::error_code::unknown;
        }
        if (timeout_ticks != osal::WAIT_FOREVER &&
            static_cast<osal::tick_t>(osal_clock_ticks() - start) >= timeout_ticks)
        {
            return osal::error_code::timeout;
        }
        osal_thread_sleep_ms(1U);
    }
}

osal::result osal_work_queue_cancel_all(osal::active_traits::work_queue_handle_t* handle) noexcept
{
    if (!handle || !handle->native)
    {
        return osal::error_code::invalid_argument;
    }

    auto* wq = static_cast<nuttx_work_queue_obj*>(handle->native);
    if (!wq->valid)
    {
        return osal::error_code::not_initialized;
    }

    nxmutex_lock(&wq->lock);
    for (auto& item : wq->items)
    {
        if (item.allocated && item.pending)
        {
            // work_cancel alone may report success after dequeue. Pin the
            // slot and let an already-dispatched trampoline observe cancellation.
            item.cancelling = true;
            nxmutex_unlock(&wq->lock);
            const int status = work_cancel_sync(wq->queue_id, &item.work);
            nxmutex_lock(&wq->lock);
            item.cancelling = false;
            if (status < 0 && status != -ENOENT)
            {
                nxmutex_unlock(&wq->lock);
                return osal::error_code::unknown;
            }
            --wq->pending_count;
            item.pending   = false;
            item.allocated = false;
        }
    }
    nxmutex_unlock(&wq->lock);

    return osal::ok();
}

std::size_t osal_work_queue_pending(const osal::active_traits::work_queue_handle_t* handle) noexcept
{
    if (!handle || !handle->native)
    {
        return 0;
    }

    auto* wq = static_cast<nuttx_work_queue_obj*>(handle->native);
    if (!wq->valid)
    {
        return 0;
    }

    nxmutex_lock(const_cast<mutex_t*>(&wq->lock));
    const auto count = wq->pending_count;
    nxmutex_unlock(const_cast<mutex_t*>(&wq->lock));

    return count;
}
