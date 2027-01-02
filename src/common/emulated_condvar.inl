// SPDX-FileCopyrightText: 2026 James Baldwin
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
///          - <microsal/microsal.hpp> already included with the correct OSAL_BACKEND_*
///          - osal_mutex_*, osal_semaphore_* already defined
///

#pragma once
#include "emulated_support.inl"

extern "C++"
{
#include <bit>
#include <limits>
}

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
    microsal::active_traits::semaphore_handle_t sem;     ///< Binary semaphore for this waiter.
    bool                                        in_use;  ///< Slot is occupied.
};

constexpr auto        emu_cv_word_bits  = std::numeric_limits<std::size_t>::digits;
constexpr std::size_t emu_cv_word_count = 1U + (OSAL_CONDVAR_MAX_WAITERS - 1U) / emu_cv_word_bits;

static constexpr std::size_t emu_cv_slot_mask(std::size_t slot) noexcept
{
    return std::size_t{1} << (slot % emu_cv_word_bits);
}

struct emulated_condvar_obj
{
    emulated_condvar_waiter                 waiters[OSAL_CONDVAR_MAX_WAITERS];
    microsal::active_traits::mutex_handle_t guard;                       ///< Protects the waiter array.
    std::size_t                             pending[emu_cv_word_count];  ///< Waiters eligible for notification.
};

static emulated_condvar_obj       emu_cv_pool[OSAL_EMULATED_CONDVAR_POOL_SIZE];
static emu_slot_pool<emu_cv_pool> emu_cv_slots;

}  // anonymous namespace

// --- public extern "C" functions -------------------------------------------

microsal::result osal_condvar_create(microsal::active_traits::condvar_handle_t* handle) noexcept
{
    if (!handle) [[unlikely]]
    {
        return microsal::error_code::invalid_argument;
    }

    auto* cv = emu_cv_slots.acquire();
    if (!cv)
    {
        return microsal::error_code::out_of_resources;
    }

    for (auto& word : cv->pending)
    {
        word = 0U;
    }
    for (auto& w : cv->waiters)
    {
        w.in_use = false;
    }

    // Create the internal guard mutex (non-recursive).
    if (!osal_mutex_create(&cv->guard, false).ok())
    {
        emu_cv_slots.release(cv);
        return microsal::error_code::out_of_resources;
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
                microsal::detail::report_unchecked_failure("creation rollback",
                                                           osal_semaphore_destroy(&cv->waiters[i].sem));
            }
            microsal::detail::report_unchecked_failure("creation rollback", osal_mutex_destroy(&cv->guard));
            emu_cv_slots.release(cv);
            return microsal::error_code::out_of_resources;
        }
        ++created_count;
    }

    handle->native = cv;
    return microsal::ok();
}

microsal::result osal_condvar_destroy(microsal::active_traits::condvar_handle_t* handle) noexcept
{
    if (!handle || !handle->native) [[unlikely]]
    {
        return microsal::ok();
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
    return microsal::ok();
}

// Follows Birrell's condvar pattern: registers the caller in the waiter
// array, releases mutex, blocks on a per-slot binary semaphore, then
// re-acquires mutex before returning.
microsal::result osal_condvar_wait(microsal::active_traits::condvar_handle_t* handle,
                                   microsal::active_traits::mutex_handle_t* mutex, microsal::tick_t timeout) noexcept
{
    if (!handle || !handle->native || !mutex) [[unlikely]]
    {
        return microsal::error_code::not_initialized;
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
            if (const auto drained = osal_semaphore_try_take(&w.sem); !drained.ok() &&
                                                                      drained != microsal::error_code::would_block &&
                                                                      drained != microsal::error_code::timeout)
            {
                microsal::detail::require_ownership(osal_mutex_unlock(&cv->guard));
                return drained;
            }
            w.in_use = true;
            my_slot  = &w;
            break;
        }
    }

    if (!my_slot)
    {
        microsal::detail::require_ownership(osal_mutex_unlock(&cv->guard));
        return microsal::error_code::out_of_resources;  // Too many concurrent waiters.
    }

    // Keep the slot private until the caller's mutex is released.
    if (const auto released = osal_mutex_unlock(mutex); !released.ok())
    {
        my_slot->in_use = false;
        microsal::detail::require_ownership(osal_mutex_unlock(&cv->guard));
        return released;
    }
    const auto slot    = static_cast<std::size_t>(my_slot - cv->waiters);
    auto&      pending = cv->pending[slot / emu_cv_word_bits];
    const auto mask    = emu_cv_slot_mask(slot);
    pending |= mask;
    microsal::detail::require_ownership(osal_mutex_unlock(&cv->guard));

    const auto       remaining = deadline.remaining();
    microsal::result r         = osal_semaphore_take(&my_slot->sem, remaining);
    if (timeout != microsal::NO_WAIT && remaining == microsal::NO_WAIT && r == microsal::error_code::would_block)
    {
        r = microsal::error_code::timeout;
    }

    // Re-acquire the caller's mutex before returning.
    microsal::detail::require_sync("condition caller relock",
                                   [&]() noexcept { return osal_mutex_lock(mutex, microsal::WAIT_FOREVER); });

    // Release the waiter slot.
    microsal::detail::require_sync("condition waiter cleanup",
                                   [&]() noexcept { return osal_mutex_lock(&cv->guard, microsal::WAIT_FOREVER); });
    my_slot->in_use = false;
    pending &= ~mask;
    microsal::detail::require_ownership(osal_mutex_unlock(&cv->guard));

    return r;
}

static microsal::result emu_cv_notify(microsal::active_traits::condvar_handle_t* handle, bool all) noexcept
{
    if (!handle || !handle->native) [[unlikely]]
    {
        return microsal::error_code::not_initialized;
    }
    auto* cv = static_cast<emulated_condvar_obj*>(handle->native);

    if (const auto locked = osal_mutex_lock(&cv->guard, microsal::WAIT_FOREVER); !locked.ok())
    {
        return locked;
    }
    const emu_scoped_unlock release{cv->guard};
    microsal::result        status = microsal::ok();
    for (std::size_t word_index = 0U; word_index < emu_cv_word_count; ++word_index)
    {
        auto& pending = cv->pending[word_index];
        auto  slots   = pending;
        while (slots != 0U)
        {
            const auto bit    = static_cast<std::size_t>(std::countr_zero(slots));
            const auto slot   = word_index * emu_cv_word_bits + bit;
            const auto posted = osal_semaphore_give(&cv->waiters[slot].sem);
            if (posted.ok())
            {
                pending &= ~emu_cv_slot_mask(slot);
            }
            else
            {
                status = posted;
            }
            if (!all)
            {
                return posted;
            }
            slots &= slots - 1U;
        }
    }
    return status;
}

microsal::result osal_condvar_notify_one(microsal::active_traits::condvar_handle_t* handle) noexcept
{
    return emu_cv_notify(handle, false);
}

microsal::result osal_condvar_notify_all(microsal::active_traits::condvar_handle_t* handle) noexcept
{
    return emu_cv_notify(handle, true);
}
