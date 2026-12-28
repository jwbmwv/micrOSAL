// SPDX-License-Identifier: Apache-2.0
/// @file emulated_condvar.inl
/// @brief Portable emulated condition-variable implementation.
/// @details Uses the OSAL's own extern "C" primitives (mutex, semaphore) so the
///          same code works on every backend that implements those primitives.
///          #include this file inside the `extern "C"` block of any backend .cpp
///          that does NOT have a native condition variable API.
///
///          The implementation follows Birrell's pattern with a bounded waiter
///          array.  Each waiting thread gets a binary semaphore slot.  notify_one
///          wakes one waiter; notify_all wakes all.
///
///          Prerequisites at the point of inclusion:
///          - <osal/osal.hpp> already included with the correct OSAL_BACKEND_*
///          - osal_mutex_*, osal_semaphore_* already defined
///
/// @copyright Copyright (c) 2026 James Baldwin. AI-assisted — see NOTICE.

#pragma once
#include "emulated_support.inl"

#include <atomic>

// ---------------------------------------------------------------------------
// Condition variable (emulated — Birrell pattern: mutex + semaphore waiters)
// ---------------------------------------------------------------------------

#ifndef OSAL_CONDVAR_MAX_WAITERS
/// @brief Maximum number of threads that can simultaneously wait on a single
///        emulated condvar.  Increase if your application has more concurrent
///        waiters.
#define OSAL_CONDVAR_MAX_WAITERS 8U
#endif

#ifndef OSAL_EMULATED_CONDVAR_POOL_SIZE
/// @brief Maximum number of emulated condvars that can exist concurrently.
#define OSAL_EMULATED_CONDVAR_POOL_SIZE 16U
#endif

namespace  // anonymous — internal to the including TU
{

struct emulated_condvar_waiter
{
    osal::active_traits::semaphore_handle_t sem;     ///< Binary semaphore for this waiter.
    bool                                    in_use;  ///< Slot is occupied.
    bool                                    signalled;
};

struct emulated_condvar_obj
{
    emulated_condvar_waiter             waiters[OSAL_CONDVAR_MAX_WAITERS];
    osal::active_traits::mutex_handle_t guard;      ///< Protects the waiter array.
    std::size_t                         n_waiters;  ///< Number of active waiters.
};

static emulated_condvar_obj       emu_cv_pool[OSAL_EMULATED_CONDVAR_POOL_SIZE];
static emu_slot_pool<emu_cv_pool> emu_cv_slots;

}  // anonymous namespace

// --- public extern "C" functions -------------------------------------------

osal::result osal_condvar_create(osal::active_traits::condvar_handle_t* handle) noexcept
{
    if (!handle) [[unlikely]]
    {
        return osal::error_code::invalid_argument;
    }

    auto* cv = emu_cv_slots.acquire();
    if (!cv)
    {
        return osal::error_code::out_of_resources;
    }

    cv->n_waiters = 0U;
    for (auto& w : cv->waiters)
    {
        w.in_use    = false;
        w.signalled = false;
    }

    // Create the internal guard mutex (non-recursive).
    if (!osal_mutex_create(&cv->guard, false).ok())
    {
        emu_cv_slots.release(cv);
        return osal::error_code::out_of_resources;
    }

    // Pre-create binary semaphores for each waiter slot.
    std::size_t created_count = 0;
    for (auto& w : cv->waiters)
    {
        if (!osal_semaphore_create(&w.sem, 0U, 1U).ok())
        {
            // Cleanup already-created semaphores (those created before this failure).
            for (std::size_t i = 0; i < created_count; ++i)
            {
                osal::detail::report_unchecked_failure("creation rollback",
                                                       osal_semaphore_destroy(&cv->waiters[i].sem));
            }
            osal::detail::report_unchecked_failure("creation rollback", osal_mutex_destroy(&cv->guard));
            emu_cv_slots.release(cv);
            return osal::error_code::out_of_resources;
        }
        ++created_count;
    }

    handle->native = cv;
    return osal::ok();
}

osal::result osal_condvar_destroy(osal::active_traits::condvar_handle_t* handle) noexcept
{
    if (!handle || !handle->native) [[unlikely]]
    {
        return osal::ok();
    }
    auto* cv = static_cast<emulated_condvar_obj*>(handle->native);

    for (auto& w : cv->waiters)
    {
        if (w.sem.native)
        {
            if (const auto result = osal_semaphore_destroy(&w.sem); !result.ok())
            {
                return result;
            }
        }
    }
    if (cv->guard.native)
    {
        if (const auto result = osal_mutex_destroy(&cv->guard); !result.ok())
        {
            return result;
        }
    }
    emu_cv_slots.release(cv);
    handle->native = nullptr;
    return osal::ok();
}

// Follows Birrell's condvar pattern: registers the caller in the waiter
// array, releases mutex, blocks on a per-slot binary semaphore, then
// re-acquires mutex before returning.
osal::result osal_condvar_wait(osal::active_traits::condvar_handle_t* handle,
                               osal::active_traits::mutex_handle_t* mutex, osal::tick_t timeout) noexcept
{
    if (!handle || !handle->native || !mutex) [[unlikely]]
    {
        return osal::error_code::not_initialized;
    }
    auto* cv = static_cast<emulated_condvar_obj*>(handle->native);

    // Acquire the internal guard to find a free waiter slot.
    const emu_deadline deadline{timeout};
    if (const auto locked = osal_mutex_lock(&cv->guard, timeout); !locked.ok())
    {
        return locked;
    }

    emulated_condvar_waiter* my_slot = nullptr;
    for (auto& w : cv->waiters)
    {
        if (!w.in_use)
        {
            if (const auto drained = osal_semaphore_try_take(&w.sem);
                !drained.ok() && drained != osal::error_code::would_block && drained != osal::error_code::timeout)
            {
                osal::detail::require_ownership(osal_mutex_unlock(&cv->guard));
                return drained;
            }
            w.in_use    = true;
            w.signalled = false;
            my_slot     = &w;
            break;
        }
    }

    if (!my_slot)
    {
        osal::detail::require_ownership(osal_mutex_unlock(&cv->guard));
        return osal::error_code::out_of_resources;  // Too many concurrent waiters.
    }

    // Keep the slot private until the caller's mutex is released.
    if (const auto released = osal_mutex_unlock(mutex); !released.ok())
    {
        my_slot->in_use = false;
        osal::detail::require_ownership(osal_mutex_unlock(&cv->guard));
        return released;
    }
    ++cv->n_waiters;
    osal::detail::require_ownership(osal_mutex_unlock(&cv->guard));

    const auto   remaining = deadline.remaining();
    osal::result r         = osal_semaphore_take(&my_slot->sem, remaining);
    if (timeout != osal::NO_WAIT && remaining == osal::NO_WAIT && r == osal::error_code::would_block)
    {
        r = osal::error_code::timeout;
    }

    // Re-acquire the caller's mutex before returning.
    osal::detail::require_sync("condition caller relock",
                               [&]() noexcept { return osal_mutex_lock(mutex, osal::WAIT_FOREVER); });

    // Release the waiter slot.
    osal::detail::require_sync("condition waiter cleanup",
                               [&]() noexcept { return osal_mutex_lock(&cv->guard, osal::WAIT_FOREVER); });
    my_slot->in_use = false;
    --cv->n_waiters;
    osal::detail::require_ownership(osal_mutex_unlock(&cv->guard));

    return r;
}

static osal::result emu_cv_notify(osal::active_traits::condvar_handle_t* handle, bool all) noexcept
{
    if (!handle || !handle->native) [[unlikely]]
    {
        return osal::error_code::not_initialized;
    }
    auto* cv = static_cast<emulated_condvar_obj*>(handle->native);

    if (const auto locked = osal_mutex_lock(&cv->guard, osal::WAIT_FOREVER); !locked.ok())
    {
        return locked;
    }
    const emu_scoped_unlock release{cv->guard};
    if (cv->n_waiters == 0U)
    {
        return osal::ok();
    }
    osal::result status = osal::ok();
    for (auto& w : cv->waiters)
    {
        if (w.in_use && !w.signalled)
        {
            const auto posted = osal_semaphore_give(&w.sem);
            w.signalled       = posted.ok();
            if (!posted.ok())
            {
                status = posted;
            }
            if (!all)
            {
                break;
            }
        }
    }
    return status;
}

osal::result osal_condvar_notify_one(osal::active_traits::condvar_handle_t* handle) noexcept
{
    return emu_cv_notify(handle, false);
}

osal::result osal_condvar_notify_all(osal::active_traits::condvar_handle_t* handle) noexcept
{
    return emu_cv_notify(handle, true);
}
