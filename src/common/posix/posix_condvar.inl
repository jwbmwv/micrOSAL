// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file posix_condvar.inl
/// @brief Shared pthread_cond_t condvar implementation for POSIX-family backends.
/// @details Include inside the extern "C" block of POSIX, Linux and QNX backends.
///          NuttX keeps its own nxsem-based condvar because it does not expose a
///          full pthread condattr interface.
///
///          Required definitions before including this file:
///          1. `cond_init_monotonic(pthread_cond_t*)` — static helper that
///             initialises a condvar with CLOCK_MONOTONIC (or falls back to
///             CLOCK_REALTIME on platforms that lack it).
///          2. `OSAL_POSIX_COND_ABS(t)` — macro that converts a tick_t timeout
///             to an absolute struct timespec on the same clock used by
///             cond_init_monotonic.  Examples:
///             @code
///             // POSIX (kCondClock = CLOCK_MONOTONIC or CLOCK_REALTIME):
///             #define OSAL_POSIX_COND_ABS(t) ms_to_abs_timespec_cond(t)
///             // Linux:
///             #define OSAL_POSIX_COND_ABS(t) ms_to_abs_timespec(t)
///             // QNX:
///             #define OSAL_POSIX_COND_ABS(t) ms_to_abs_mono(t)
///             @endcode
///
///          The handle stores a raw `pthread_cond_t*` in handle->native.
///
///          Prerequisites: <pthread.h> included, extern "C" scope active,
///                         cond_init_monotonic and OSAL_POSIX_COND_ABS defined.

#pragma once

// -------------------------------------------------------------------------
// Condition variable (native — pthread_cond_t)
// -------------------------------------------------------------------------

// Allocates a heap `pthread_cond_t` and initialises it via
// `cond_init_monotonic()` (supplied by the including backend).
microsal::result osal_condvar_create(microsal::active_traits::condvar_handle_t* handle) noexcept
{
    if (!handle)
    {
        return microsal::error_code::invalid_argument;
    }
    auto* cv = new (std::nothrow) pthread_cond_t;
    if (!cv)
    {
        return microsal::error_code::out_of_resources;
    }
    if (cond_init_monotonic(cv) != 0)
    {
        delete cv;
        return microsal::error_code::out_of_resources;
    }
    handle->native = cv;
    return microsal::ok();
}

microsal::result osal_condvar_destroy(microsal::active_traits::condvar_handle_t* handle) noexcept
{
    if (!handle || !handle->native)
    {
        return microsal::ok();
    }
    if (const int rc = pthread_cond_destroy(static_cast<pthread_cond_t*>(handle->native)); rc != 0)
    {
        if (rc == EBUSY)
        {
            return microsal::error_code::would_block;
        }
        return rc == EINVAL ? microsal::error_code::invalid_argument : microsal::error_code::unknown;
    }
    delete static_cast<pthread_cond_t*>(handle->native);
    handle->native = nullptr;
    return microsal::ok();
}

// Delegates to `pthread_cond_wait` (infinite) or `pthread_cond_timedwait`
// with an absolute deadline derived from `OSAL_POSIX_COND_ABS(timeout)`.
microsal::result osal_condvar_wait(microsal::active_traits::condvar_handle_t* handle,
                                   microsal::active_traits::mutex_handle_t* mutex, microsal::tick_t timeout) noexcept
{
    if (!handle || !handle->native || !mutex || !mutex->native)
    {
        return microsal::error_code::not_initialized;
    }
    auto* cv  = static_cast<pthread_cond_t*>(handle->native);
    auto* mtx = static_cast<pthread_mutex_t*>(mutex->native);

    if (timeout == microsal::WAIT_FOREVER)
    {
        const int rc = pthread_cond_wait(cv, mtx);
        return (rc == 0) ? microsal::ok() : microsal::result{microsal::error_code::unknown};
    }
    const struct timespec abs = OSAL_POSIX_COND_ABS(timeout);
    const int             rc  = pthread_cond_timedwait(cv, mtx, &abs);
    return (rc == 0) ? microsal::ok() : microsal::error_code::timeout;
}

microsal::result osal_condvar_notify_one(microsal::active_traits::condvar_handle_t* handle) noexcept
{
    if (!handle || !handle->native)
    {
        return microsal::error_code::not_initialized;
    }
    const int rc = pthread_cond_signal(static_cast<pthread_cond_t*>(handle->native));
    if (rc == 0)
    {
        return microsal::ok();
    }
    return rc == EAGAIN ? microsal::error_code::out_of_resources : microsal::error_code::unknown;
}

microsal::result osal_condvar_notify_all(microsal::active_traits::condvar_handle_t* handle) noexcept
{
    if (!handle || !handle->native)
    {
        return microsal::error_code::not_initialized;
    }
    const int rc = pthread_cond_broadcast(static_cast<pthread_cond_t*>(handle->native));
    if (rc == 0)
    {
        return microsal::ok();
    }
    return rc == EAGAIN ? microsal::error_code::out_of_resources : microsal::error_code::unknown;
}
