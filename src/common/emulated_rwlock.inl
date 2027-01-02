// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file emulated_rwlock.inl
/// @brief Portable emulated read-write lock implementation.
/// @details Uses the OSAL's own extern "C" primitives (mutex, condvar) so the
///          same code works on every backend that implements those primitives.
///          #include this file inside the `extern "C"` block of any backend .cpp
///          that does NOT have a native read-write lock API.
///
///          Implementation: a mutex protects [reader_count, writer_active].
///          Writers wait until reader_count == 0 && !writer_active.
///          Readers wait until !writer_active.
///          broadcast on unlock ensures all waiters re-check the predicate.
///
///          Prerequisites at the point of inclusion:
///          - <microsal/microsal.hpp> already included with the correct OSAL_BACKEND_*
///          - osal_mutex_*, osal_condvar_* already defined
///

#pragma once
#include "emulated_support.inl"

#include <atomic>

// ---------------------------------------------------------------------------
// Read-write lock (emulated — OSAL mutex + condvar + counter)
// ---------------------------------------------------------------------------

#ifndef OSAL_EMULATED_RWLOCK_POOL_SIZE
/// @brief Maximum number of emulated rwlocks that can exist concurrently.
#define OSAL_EMULATED_RWLOCK_POOL_SIZE 8U
#endif

namespace  // anonymous — internal to the including TU
{

struct emulated_rwlock_obj
{
    microsal::active_traits::mutex_handle_t   guard;          ///< Protects the state below.
    microsal::active_traits::condvar_handle_t cv;             ///< Signals state changes.
    std::size_t                               reader_count;   ///< Number of active readers.
    bool                                      writer_active;  ///< True while a writer holds the lock.
};

static emulated_rwlock_obj        emu_rw_pool[OSAL_EMULATED_RWLOCK_POOL_SIZE];
static emu_slot_pool<emu_rw_pool> emu_rw_slots;

}  // anonymous namespace

// --- public extern "C" functions -------------------------------------------

// Internally allocates a guard mutex and a condvar from their
// respective OSAL pools.
microsal::result osal_rwlock_create(microsal::active_traits::rwlock_handle_t* handle) noexcept
{
    if (!handle) [[unlikely]]
    {
        return microsal::error_code::invalid_argument;
    }

    auto* rw = emu_rw_slots.acquire();
    if (!rw)
    {
        return microsal::error_code::out_of_resources;
    }

    rw->reader_count  = 0U;
    rw->writer_active = false;

    if (!osal_mutex_create(&rw->guard, false).ok())
    {
        emu_rw_slots.release(rw);
        return microsal::error_code::out_of_resources;
    }

    if (!osal_condvar_create(&rw->cv).ok())
    {
        microsal::detail::report_unchecked_failure("creation rollback", osal_mutex_destroy(&rw->guard));
        emu_rw_slots.release(rw);
        return microsal::error_code::out_of_resources;
    }

    handle->native = rw;
    return microsal::ok();
}

microsal::result osal_rwlock_destroy(microsal::active_traits::rwlock_handle_t* handle) noexcept
{
    if (!handle || !handle->native) [[unlikely]]
    {
        return microsal::ok();
    }
    auto* rw = static_cast<emulated_rwlock_obj*>(handle->native);

    if (rw->cv.native)
    {
        if (const auto result = osal_condvar_destroy(&rw->cv); !result.ok())
        {
            return result;
        }
    }
    if (rw->guard.native)
    {
        if (const auto result = osal_mutex_destroy(&rw->guard); !result.ok())
        {
            return result;
        }
    }
    emu_rw_slots.release(rw);
    handle->native = nullptr;
    return microsal::ok();
}

// Multiple readers may hold the lock concurrently.
microsal::result osal_rwlock_read_lock(microsal::active_traits::rwlock_handle_t* handle,
                                       microsal::tick_t                          timeout_ticks) noexcept
{
    if (!handle || !handle->native) [[unlikely]]
    {
        return microsal::error_code::not_initialized;
    }
    auto* rw = static_cast<emulated_rwlock_obj*>(handle->native);

    const emu_deadline deadline{timeout_ticks};
    if (const auto status = osal_mutex_lock(&rw->guard, timeout_ticks); !status.ok())
    {
        return status;
    }
    const emu_scoped_unlock release{rw->guard};

    while (rw->writer_active)
    {
        const auto remaining = deadline.remaining();
        if (remaining == microsal::NO_WAIT)
        {
            return timeout_ticks == microsal::NO_WAIT ? microsal::error_code::would_block
                                                      : microsal::error_code::timeout;
        }
        const auto r = osal_condvar_wait(&rw->cv, &rw->guard, remaining);
        if (!r.ok() && (timeout_ticks == microsal::WAIT_FOREVER || r != microsal::error_code::timeout))
        {
            return r;
        }
    }

    ++rw->reader_count;
    return microsal::ok();
}

// If this is the last active reader, waiting writers are broadcast.
microsal::result osal_rwlock_read_unlock(microsal::active_traits::rwlock_handle_t* handle) noexcept
{
    if (!handle || !handle->native) [[unlikely]]
    {
        return microsal::error_code::not_initialized;
    }
    auto* rw = static_cast<emulated_rwlock_obj*>(handle->native);

    microsal::result notified = microsal::ok();
    if (const auto locked = osal_mutex_lock(&rw->guard, microsal::WAIT_FOREVER); !locked.ok())
    {
        return locked;
    }
    const emu_scoped_unlock release{rw->guard};
    if (rw->reader_count == 0U)
    {
        return microsal::error_code::invalid_argument;  // Not locked for reading.
    }
    // Waiters cannot recheck until guard release. Keep ownership on failure.
    if (rw->reader_count == 1U)
    {
        notified = osal_condvar_notify_all(&rw->cv);
    }
    if (notified.ok())
    {
        --rw->reader_count;
    }
    return notified;
}

microsal::result osal_rwlock_write_lock(microsal::active_traits::rwlock_handle_t* handle,
                                        microsal::tick_t                          timeout_ticks) noexcept
{
    if (!handle || !handle->native) [[unlikely]]
    {
        return microsal::error_code::not_initialized;
    }
    auto* rw = static_cast<emulated_rwlock_obj*>(handle->native);

    const emu_deadline deadline{timeout_ticks};
    if (const auto status = osal_mutex_lock(&rw->guard, timeout_ticks); !status.ok())
    {
        return status;
    }
    const emu_scoped_unlock release{rw->guard};

    while (rw->writer_active || rw->reader_count > 0U)
    {
        const auto remaining = deadline.remaining();
        if (remaining == microsal::NO_WAIT)
        {
            return timeout_ticks == microsal::NO_WAIT ? microsal::error_code::would_block
                                                      : microsal::error_code::timeout;
        }
        const auto r = osal_condvar_wait(&rw->cv, &rw->guard, remaining);
        if (!r.ok() && (timeout_ticks == microsal::WAIT_FOREVER || r != microsal::error_code::timeout))
        {
            return r;
        }
    }

    rw->writer_active = true;
    return microsal::ok();
}

microsal::result osal_rwlock_write_unlock(microsal::active_traits::rwlock_handle_t* handle) noexcept
{
    if (!handle || !handle->native) [[unlikely]]
    {
        return microsal::error_code::not_initialized;
    }
    auto* rw = static_cast<emulated_rwlock_obj*>(handle->native);

    microsal::result notified = microsal::ok();
    if (const auto locked = osal_mutex_lock(&rw->guard, microsal::WAIT_FOREVER); !locked.ok())
    {
        return locked;
    }
    const emu_scoped_unlock release{rw->guard};
    if (!rw->writer_active)
    {
        return microsal::error_code::invalid_argument;  // Not locked for writing.
    }
    notified = osal_condvar_notify_all(&rw->cv);
    if (notified.ok())
    {
        rw->writer_active = false;
    }
    return notified;
}
