// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file posix_rwlock.inl
/// @brief Shared pthread_rwlock_t implementation for POSIX-family backends.
/// @details Include inside the extern "C" block of any backend that uses
///          pthread_rwlock_t.  All six read-write lock functions are identical
///          across POSIX, Linux, NuttX and QNX modulo the clock used for timed
///          waits, which is encapsulated by the OSAL_POSIX_RW_ABS macro.
///
///          Required macro — define once in the owning .cpp before this include:
///          @code
///          // POSIX (CLOCK_REALTIME — mandated by pthread_rwlock_timedrdlock):
///          #define OSAL_POSIX_RW_ABS(t)  ms_to_abs_timespec_realtime(t)
///
///          // Deadlines must match the native timed-lock clock.
///          // Standard pthread_rwlock_timed*lock uses CLOCK_REALTIME.
///          @endcode
///
///          Prerequisites: <pthread.h> included, extern "C" scope active,
///                         OSAL_POSIX_RW_ABS(t) defined.

#pragma once

// -------------------------------------------------------------------------
// Read-write lock (native — pthread_rwlock_t)
// -------------------------------------------------------------------------

microsal::result osal_rwlock_create(microsal::active_traits::rwlock_handle_t* handle) noexcept
{
    if (!handle)
    {
        return microsal::error_code::invalid_argument;
    }
    auto* rw = new (std::nothrow) pthread_rwlock_t;
    if (!rw)
    {
        return microsal::error_code::out_of_resources;
    }
    const int rc = pthread_rwlock_init(rw, nullptr);
    if (rc != 0)
    {
        delete rw;
        return microsal::error_code::out_of_resources;
    }
    handle->native = rw;
    return microsal::ok();
}

microsal::result osal_rwlock_destroy(microsal::active_traits::rwlock_handle_t* handle) noexcept
{
    if (!handle || !handle->native)
    {
        return microsal::ok();
    }
    if (const int rc = pthread_rwlock_destroy(static_cast<pthread_rwlock_t*>(handle->native)); rc != 0)
    {
        if (rc == EBUSY)
        {
            return microsal::error_code::would_block;
        }
        return rc == EINVAL ? microsal::error_code::invalid_argument : microsal::error_code::unknown;
    }
    delete static_cast<pthread_rwlock_t*>(handle->native);
    handle->native = nullptr;
    return microsal::ok();
}

microsal::result osal_rwlock_read_lock(microsal::active_traits::rwlock_handle_t* handle,
                                       microsal::tick_t                          timeout_ticks) noexcept
{
    if (!handle || !handle->native)
    {
        return microsal::error_code::not_initialized;
    }
    auto* rw = static_cast<pthread_rwlock_t*>(handle->native);
    if (timeout_ticks == microsal::WAIT_FOREVER)
    {
        const int rc = pthread_rwlock_rdlock(rw);
        return (rc == 0) ? microsal::ok() : microsal::result{microsal::error_code::unknown};
    }
    if (timeout_ticks == microsal::NO_WAIT)
    {
        const int rc = pthread_rwlock_tryrdlock(rw);
        return rc == 0 ? microsal::ok()
                       : (rc == EBUSY ? microsal::error_code::would_block : microsal::error_code::unknown);
    }
    const struct timespec abs = OSAL_POSIX_RW_ABS(timeout_ticks);
    const int             rc  = pthread_rwlock_timedrdlock(rw, &abs);
    return rc == 0 ? microsal::ok() : (rc == ETIMEDOUT ? microsal::error_code::timeout : microsal::error_code::unknown);
}

microsal::result osal_rwlock_read_unlock(microsal::active_traits::rwlock_handle_t* handle) noexcept
{
    if (!handle || !handle->native)
    {
        return microsal::error_code::not_initialized;
    }
    const int rc = pthread_rwlock_unlock(static_cast<pthread_rwlock_t*>(handle->native));
    return (rc == 0) ? microsal::ok() : microsal::result{microsal::error_code::unknown};
}

microsal::result osal_rwlock_write_lock(microsal::active_traits::rwlock_handle_t* handle,
                                        microsal::tick_t                          timeout_ticks) noexcept
{
    if (!handle || !handle->native)
    {
        return microsal::error_code::not_initialized;
    }
    auto* rw = static_cast<pthread_rwlock_t*>(handle->native);
    if (timeout_ticks == microsal::WAIT_FOREVER)
    {
        const int rc = pthread_rwlock_wrlock(rw);
        return (rc == 0) ? microsal::ok() : microsal::result{microsal::error_code::unknown};
    }
    if (timeout_ticks == microsal::NO_WAIT)
    {
        const int rc = pthread_rwlock_trywrlock(rw);
        return rc == 0 ? microsal::ok()
                       : (rc == EBUSY ? microsal::error_code::would_block : microsal::error_code::unknown);
    }
    const struct timespec abs = OSAL_POSIX_RW_ABS(timeout_ticks);
    const int             rc  = pthread_rwlock_timedwrlock(rw, &abs);
    return rc == 0 ? microsal::ok() : (rc == ETIMEDOUT ? microsal::error_code::timeout : microsal::error_code::unknown);
}

microsal::result osal_rwlock_write_unlock(microsal::active_traits::rwlock_handle_t* handle) noexcept
{
    if (!handle || !handle->native)
    {
        return microsal::error_code::not_initialized;
    }
    const int rc = pthread_rwlock_unlock(static_cast<pthread_rwlock_t*>(handle->native));
    return (rc == 0) ? microsal::ok() : microsal::result{microsal::error_code::unknown};
}
