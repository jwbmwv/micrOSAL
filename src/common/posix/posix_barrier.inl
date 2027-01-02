// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file posix_barrier.inl
/// @brief Native pthread_barrier_t implementation for POSIX-family backends.
/// @details Implements the three OSAL barrier functions using
///          @c pthread_barrier_init / @c pthread_barrier_destroy /
///          @c pthread_barrier_wait.
///
///          All four POSIX-family backends (POSIX, Linux, NuttX, QNX) share
///          this implementation.  @c pthread_barrier_wait does not take a
///          timeout so no clock macro is required.
///
///          @c PTHREAD_BARRIER_SERIAL_THREAD is mapped to
///          @c microsal::error_code::barrier_serial; all other threads get
///          @c microsal::ok().
///
///          Prerequisites: @c <pthread.h> included, @c extern "C" scope active.
///

#pragma once

// ---------------------------------------------------------------------------
// Barrier (native — pthread_barrier_t)
// ---------------------------------------------------------------------------

microsal::result osal_barrier_create(microsal::active_traits::barrier_handle_t* handle, unsigned count) noexcept
{
    if (!handle || count == 0U)
    {
        return microsal::error_code::invalid_argument;
    }
    auto* b = new (std::nothrow) pthread_barrier_t;
    if (!b)
    {
        return microsal::error_code::out_of_resources;
    }
    const int rc = pthread_barrier_init(b, nullptr, count);
    if (rc != 0)
    {
        delete b;
        return microsal::error_code::out_of_resources;
    }
    handle->native = b;
    return microsal::ok();
}

microsal::result osal_barrier_destroy(microsal::active_traits::barrier_handle_t* handle) noexcept
{
    if (!handle || !handle->native)
    {
        return microsal::ok();
    }
    if (const int rc = pthread_barrier_destroy(static_cast<pthread_barrier_t*>(handle->native)); rc != 0)
    {
        if (rc == EBUSY)
        {
            return microsal::error_code::would_block;
        }
        return rc == EINVAL ? microsal::error_code::invalid_argument : microsal::error_code::unknown;
    }
    delete static_cast<pthread_barrier_t*>(handle->native);
    handle->native = nullptr;
    return microsal::ok();
}

// Blocks until count threads have called this function.  The
// last (Nth) arriving thread receives
// error_code::barrier_serial (matching
// PTHREAD_BARRIER_SERIAL_THREAD semantics); all other threads
// receive microsal::ok().
microsal::result osal_barrier_wait(microsal::active_traits::barrier_handle_t* handle) noexcept
{
    if (!handle || !handle->native)
    {
        return microsal::error_code::not_initialized;
    }
    const int rc = pthread_barrier_wait(static_cast<pthread_barrier_t*>(handle->native));
    if (rc == PTHREAD_BARRIER_SERIAL_THREAD)
    {
        return microsal::error_code::barrier_serial;
    }
    if (rc != 0)
    {
        return microsal::error_code::unknown;
    }
    return microsal::ok();
}
