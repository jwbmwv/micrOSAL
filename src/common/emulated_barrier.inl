// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file emulated_barrier.inl
/// @brief Portable emulated barrier implementation.
/// @details Uses the OSAL's own extern "C" primitives (mutex + condvar) so the
///          same code works on every backend that exposes those MicrOSAL
///          building blocks. The barrier uses a generation counter so waiters
///          can distinguish the current rendezvous cycle from the next one.
///
///          #include inside the `extern "C"` block of any backend .cpp where
///          MicrOSAL provides barrier support via shared emulation.
///

#pragma once
#include "emulated_support.inl"

#include <microsal/detail/atomic_compat.hpp>

#ifndef OSAL_EMULATED_BARRIER_POOL_SIZE
/// @brief Maximum number of emulated barriers that can exist concurrently.
#define OSAL_EMULATED_BARRIER_POOL_SIZE 8U
#endif

namespace
{

struct emulated_barrier_obj
{
    microsal::active_traits::mutex_handle_t   guard;
    microsal::active_traits::condvar_handle_t cv;
    unsigned                                  threshold;
    unsigned                                  arrived;
    unsigned                                  generation;
};

static emulated_barrier_obj            emu_barrier_pool[OSAL_EMULATED_BARRIER_POOL_SIZE];
static emu_slot_pool<emu_barrier_pool> emu_barrier_slots;

}  // namespace

microsal::result osal_barrier_create(microsal::active_traits::barrier_handle_t* handle, unsigned count) noexcept
{
    if (!handle || (count == 0U)) [[unlikely]]
    {
        if (handle)
        {
            handle->native = nullptr;
        }
        return microsal::error_code::invalid_argument;
    }

    auto* barrier = emu_barrier_slots.acquire();
    if (!barrier)
    {
        handle->native = nullptr;
        return microsal::error_code::out_of_resources;
    }

    barrier->threshold  = count;
    barrier->arrived    = 0U;
    barrier->generation = 0U;

    if (!osal_mutex_create(&barrier->guard, false).ok())
    {
        emu_barrier_slots.release(barrier);
        handle->native = nullptr;
        return microsal::error_code::out_of_resources;
    }

    if (!osal_condvar_create(&barrier->cv).ok())
    {
        microsal::detail::report_unchecked_failure("creation rollback", osal_mutex_destroy(&barrier->guard));
        emu_barrier_slots.release(barrier);
        handle->native = nullptr;
        return microsal::error_code::out_of_resources;
    }

    handle->native = barrier;
    return microsal::ok();
}

microsal::result osal_barrier_destroy(microsal::active_traits::barrier_handle_t* handle) noexcept
{
    if (!handle || !handle->native) [[unlikely]]
    {
        return microsal::ok();
    }

    auto* barrier = static_cast<emulated_barrier_obj*>(handle->native);
    if (barrier->cv.native)
    {
        if (const auto result = osal_condvar_destroy(&barrier->cv); !result.ok())
        {
            return result;
        }
    }
    if (barrier->guard.native)
    {
        if (const auto result = osal_mutex_destroy(&barrier->guard); !result.ok())
        {
            return result;
        }
    }
    emu_barrier_slots.release(barrier);
    handle->native = nullptr;
    return microsal::ok();
}

microsal::result osal_barrier_wait(microsal::active_traits::barrier_handle_t* handle) noexcept
{
    if (!handle || !handle->native) [[unlikely]]
    {
        return microsal::error_code::not_initialized;
    }

    auto*            barrier = static_cast<emulated_barrier_obj*>(handle->native);
    microsal::result r       = osal_mutex_lock(&barrier->guard, microsal::WAIT_FOREVER);
    if (!r.ok())
    {
        return r;
    }

    const emu_scoped_unlock release{barrier->guard};
    const unsigned          generation = barrier->generation;
    ++barrier->arrived;

    if (barrier->arrived == barrier->threshold)
    {
        r = osal_condvar_notify_all(&barrier->cv);
        if (r.ok())
        {
            barrier->arrived = 0U;
            ++barrier->generation;
        }
        else
        {
            // Already notified peers recheck the unchanged generation.
            --barrier->arrived;
        }
        return r.ok() ? microsal::result{microsal::error_code::barrier_serial} : r;
    }

    while (generation == barrier->generation)
    {
        r = osal_condvar_wait(&barrier->cv, &barrier->guard, microsal::WAIT_FOREVER);
        if (!r.ok())
        {
            if (generation == barrier->generation)
            {
                --barrier->arrived;
            }
            return r;
        }
    }

    return microsal::ok();
}
