// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file posix_pthread_work_queue.inl
/// @brief Shared pthread-based work-queue implementation for POSIX-family backends.
/// @details Implements osal_work_queue_* using a dedicated pthread worker thread,
///          a ring buffer, and a pthread_mutex_t + pthread_cond_t.  Include inside
///          the extern "C" block of POSIX and Linux backends.
///
///          NuttX uses its native work queue. QNX uses ../emulated_work_queue.inl.
///
///          Required definitions before including this file:
///          1. `cond_init_monotonic(pthread_cond_t*)` — initialises a condvar
///             with CLOCK_MONOTONIC (or fallback).
///          2. `OSAL_POSIX_COND_ABS(t)` — absolute timespec for condvar timed
///             waits on the same clock used by cond_init_monotonic.
///
///          Prerequisites: <pthread.h>, <new>, <cstring> included, extern "C"
///                         scope active, cond_init_monotonic and
///                         OSAL_POSIX_COND_ABS defined.

#pragma once
#include "../work_queue_progress.inl"

// -------------------------------------------------------------------------
// Work queue (emulated — dedicated pthread + ring buffer)
// -------------------------------------------------------------------------

namespace
{
struct posix_wq_obj
{
    microsal::work_item* ring;
    std::size_t          capacity;
    std::size_t          head;
    std::size_t          tail;
    std::size_t          count;
    work_queue_progress  progress;

    pthread_mutex_t mutex;
    pthread_cond_t  not_empty;  ///< signalled when an item is enqueued
    pthread_cond_t  flushed;    ///< signalled when the completion sequence advances
    pthread_t       worker;

    bool sleeping{};
    bool stop;
    // Only the serialized owner advances cleanup. Never join a reaped ID twice.
    bool           joined{};
    queue_lifetime lifetime;
    unsigned       flush_distance{};
};
}  // namespace

static void posix_wq_notify_flush(posix_wq_obj* wq) noexcept
{
    microsal::detail::require_sync("pthread flush broadcast",
                                   [wq]() noexcept -> microsal::result
                                   {
                                       const int rc = pthread_cond_broadcast(&wq->flushed);
                                       if (rc == 0)
                                       {
                                           return microsal::ok();
                                       }
                                       return rc == EAGAIN ? microsal::error_code::out_of_resources
                                                           : microsal::error_code::unknown;
                                   });
}

static void* posix_wq_worker(void* arg) noexcept
{
    auto* wq = static_cast<posix_wq_obj*>(arg);
    pthread_mutex_lock(&wq->mutex);
    while (true)
    {
        while (wq->count == 0U && !wq->stop)
        {
            wq->sleeping = true;
            pthread_cond_wait(&wq->not_empty, &wq->mutex);
            wq->sleeping = false;
        }
        if (wq->stop && wq->count == 0U)
        {
            pthread_mutex_unlock(&wq->mutex);
            break;
        }
        microsal::work_item item = wq->ring[wq->head];
        if (++wq->head == wq->capacity)
        {
            wq->head = 0U;
        }
        --wq->count;
        pthread_mutex_unlock(&wq->mutex);

        item.func(item.arg);

        pthread_mutex_lock(&wq->mutex);
        if (wq->progress.complete(wq->count, wq->flush_distance))
        {
            posix_wq_notify_flush(wq);
        }
        // Reuse the completion lock to dequeue the next callback.
    }
    return nullptr;
}

// -------------------------------------------------------------------------
// Work queue (emulated — dedicated pthread + ring buffer)
// -------------------------------------------------------------------------

// Spawns a dedicated `pthread` worker that dequeues and executes submitted
// items in FIFO order using a heap-allocated ring buffer.  stack is
// ignored (pthreads manage their own stacks).
microsal::result osal_work_queue_create(microsal::active_traits::work_queue_handle_t* handle, void* /*stack*/,
                                        std::size_t /*stack_bytes*/, std::size_t depth, const char* /*name*/) noexcept
{
    if (!handle || depth == 0U)
    {
        return microsal::error_code::invalid_argument;
    }
    if (handle->native)
    {
        return microsal::error_code::already_exists;
    }
    auto* wq = new (std::nothrow) posix_wq_obj{};
    if (!wq)
    {
        return microsal::error_code::out_of_resources;
    }
    wq->ring = new (std::nothrow) microsal::work_item[depth];
    if (!wq->ring)
    {
        delete wq;
        return microsal::error_code::out_of_resources;
    }
    wq->capacity = depth;
    wq->head     = 0U;
    wq->tail     = 0U;
    wq->count    = 0U;
    wq->stop     = false;

    if (!wq->lifetime.init(wq->mutex, wq->not_empty, wq->flushed))
    {
        delete[] wq->ring;
        delete wq;
        return microsal::error_code::out_of_resources;
    }

    const int rc = pthread_create(&wq->worker, nullptr, posix_wq_worker, wq);
    if (rc != 0)
    {
        pthread_cond_destroy(&wq->flushed);
        pthread_cond_destroy(&wq->not_empty);
        pthread_mutex_destroy(&wq->mutex);
        delete[] wq->ring;
        delete wq;
        return microsal::error_code::out_of_resources;
    }
    handle->native = static_cast<void*>(wq);
    return microsal::ok();
}

microsal::result osal_work_queue_destroy(microsal::active_traits::work_queue_handle_t* handle) noexcept
{
    if (!handle || !handle->native)
    {
        return microsal::ok();
    }
    auto* wq = static_cast<posix_wq_obj*>(handle->native);
    if (!wq->joined)
    {
        if (pthread_equal(pthread_self(), wq->worker))
        {
            return microsal::error_code::not_supported;
        }
        if (pthread_mutex_lock(&wq->mutex) != 0)
        {
            return microsal::error_code::unknown;
        }
        wq->stop       = true;
        const int wake = pthread_cond_signal(&wq->not_empty);
        pthread_mutex_unlock(&wq->mutex);
        if (wake != 0 || pthread_join(wq->worker, nullptr) != 0)
        {
            return microsal::error_code::unknown;
        }
        wq->joined = true;
    }
    if (!wq->lifetime.release(wq->mutex, wq->not_empty, wq->flushed))
    {
        return microsal::error_code::unknown;
    }
    delete[] wq->ring;
    delete wq;
    handle->native = nullptr;
    return microsal::ok();
}

microsal::result osal_work_queue_submit(microsal::active_traits::work_queue_handle_t* handle, osal_work_func_t func,
                                        void* arg) noexcept
{
    if (!handle || !handle->native)
    {
        return microsal::error_code::not_initialized;
    }
    if (!func)
    {
        return microsal::error_code::invalid_argument;
    }
    auto* wq = static_cast<posix_wq_obj*>(handle->native);
    if (pthread_mutex_lock(&wq->mutex) != 0)
    {
        return microsal::error_code::unknown;
    }
    if (wq->stop)
    {
        pthread_mutex_unlock(&wq->mutex);
        return microsal::error_code::not_initialized;
    }
    if (wq->count >= wq->capacity)
    {
        pthread_mutex_unlock(&wq->mutex);
        return microsal::error_code::overflow;
    }
    if (wq->sleeping && wq->count == 0U && pthread_cond_signal(&wq->not_empty) != 0)
    {
        pthread_mutex_unlock(&wq->mutex);
        return microsal::error_code::unknown;
    }
    wq->ring[wq->tail] = microsal::work_item{func, arg};
    if (++wq->tail == wq->capacity)
    {
        wq->tail = 0U;
    }
    ++wq->count;
    ++wq->progress.submitted;
    pthread_mutex_unlock(&wq->mutex);
    return microsal::ok();
}

microsal::result osal_work_queue_submit_from_isr(microsal::active_traits::work_queue_handle_t* /*handle*/,
                                                 osal_work_func_t /*func*/, void* /*arg*/) noexcept
{
    return microsal::error_code::not_supported;
}

// Snapshot accepted work without adding anything to the ring.
microsal::result osal_work_queue_flush(microsal::active_traits::work_queue_handle_t* handle,
                                       microsal::tick_t                              timeout) noexcept
{
    if (!handle || !handle->native)
    {
        return microsal::error_code::not_initialized;
    }
    auto* wq = static_cast<posix_wq_obj*>(handle->native);
    if (wq->joined || pthread_equal(pthread_self(), wq->worker))
    {
        return microsal::error_code::not_supported;
    }

    timespec ts{};
    int      lock_status{};
    if (timeout == microsal::WAIT_FOREVER)
    {
        lock_status = pthread_mutex_lock(&wq->mutex);
    }
    else if (timeout == microsal::NO_WAIT)
    {
        lock_status = pthread_mutex_trylock(&wq->mutex);
    }
    else
    {
        lock_status = pthread_mutex_trylock(&wq->mutex);
        if (lock_status == 0 && wq->progress.reached(wq->progress.submitted))
        {
            pthread_mutex_unlock(&wq->mutex);
            return microsal::ok();
        }
        ts = OSAL_POSIX_COND_ABS(timeout);
        if (lock_status == EBUSY)
        {
            const auto lock_deadline =
                microsal::detail::backend_timeout_adapter::to_abs_timespec(CLOCK_REALTIME, timeout);
            lock_status = pthread_mutex_timedlock(&wq->mutex, &lock_deadline);
        }
    }
    if (lock_status != 0)
    {
        return microsal::detail::pthread_mutex_status(lock_status);
    }
    const auto target = wq->progress.submitted;
    while (!wq->progress.reached(target))
    {
        if (timeout == microsal::NO_WAIT)
        {
            pthread_mutex_unlock(&wq->mutex);
            return microsal::error_code::timeout;
        }
        work_queue_progress::register_flush(wq->flush_distance, target - wq->progress.retired);
        const int rc = timeout == microsal::WAIT_FOREVER ? pthread_cond_wait(&wq->flushed, &wq->mutex)
                                                         : pthread_cond_timedwait(&wq->flushed, &wq->mutex, &ts);
        if (rc != 0 && !wq->progress.reached(target))
        {
            pthread_mutex_unlock(&wq->mutex);
            return rc == ETIMEDOUT ? microsal::error_code::timeout : microsal::error_code::unknown;
        }
    }
    pthread_mutex_unlock(&wq->mutex);
    return microsal::ok();
}

microsal::result osal_work_queue_cancel_all(microsal::active_traits::work_queue_handle_t* handle) noexcept
{
    if (!handle || !handle->native)
    {
        return microsal::error_code::not_initialized;
    }
    auto* wq = static_cast<posix_wq_obj*>(handle->native);
    pthread_mutex_lock(&wq->mutex);
    if (wq->stop)
    {
        pthread_mutex_unlock(&wq->mutex);
        return microsal::error_code::not_initialized;
    }
    if (wq->progress.cancel(wq->count) && wq->flush_distance != 0U)
    {
        posix_wq_notify_flush(wq);
        wq->flush_distance = 0U;
    }
    wq->head  = 0U;
    wq->tail  = 0U;
    wq->count = 0U;
    pthread_mutex_unlock(&wq->mutex);
    return microsal::ok();
}

std::size_t osal_work_queue_pending(const microsal::active_traits::work_queue_handle_t* handle) noexcept
{
    if (!handle || !handle->native)
    {
        return 0U;
    }
    auto* wq = static_cast<posix_wq_obj*>(handle->native);
    pthread_mutex_lock(&wq->mutex);
    const std::size_t pending = wq->count;
    pthread_mutex_unlock(&wq->mutex);
    return pending;
}
