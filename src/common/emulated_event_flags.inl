// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file emulated_event_flags.inl
/// @brief Portable emulated event-flags implementation.
/// @details Uses the OSAL's own extern "C" primitives (mutex, semaphore) so the
///          same code works on every backend that implements those primitives.
///          #include this file inside the `extern "C"` block of any backend .cpp
///          that does NOT have a native event-flag-group API.
///
///          Design (per-waiter semaphore array — inspired by Birrell's condvar):
///          ──────────────────────────────────────────────────────────────────────
///          • A guard mutex protects the bits variable and the waiter array.
///          • Each waiting thread occupies a slot with a binary semaphore.
///          • set() : lock guard, OR bits, give waiters whose predicates can now
///                    be satisfied, unlock guard.
///          • set_isr() : atomic OR on bits,
///                        give_isr waiters whose predicates can now be satisfied.
///          • clear() : lock guard, AND‑invert bits, unlock guard.
///          • get() : atomic read.
///          • wait_any/all() : lock guard → quick-check → if not matched,
///                  claim waiter slot → re-check once → unlock guard → loop
///                  {semaphore_take(remaining) → lock guard → re-check → …}
///                  → release slot → unlock guard.
///
///          ISR safety: set_isr uses atomic bit updates plus osal_semaphore_give_isr.
///          Backends without has_isr_event_flags support reject set_isr() rather
///          than silently degrading to a polling-only wakeup.
///
///          Prerequisites at the point of inclusion:
///          - <microsal/microsal.hpp> already included with the correct OSAL_BACKEND_*
///          - osal_mutex_*, osal_semaphore_*, osal_clock_ticks already defined
///

#pragma once
#include "emulated_support.inl"

#include <microsal/detail/atomic_compat.hpp>

// ---------------------------------------------------------------------------
// Event flags (emulated — OSAL mutex + per-waiter semaphores)
// ---------------------------------------------------------------------------

#ifndef OSAL_EVENT_FLAGS_MAX_WAITERS
/// @brief Maximum number of threads that can simultaneously wait on a single
///        emulated event-flags group.
#define OSAL_EVENT_FLAGS_MAX_WAITERS 8U
#endif

#ifndef OSAL_EMULATED_EVENT_FLAGS_POOL_SIZE
/// @brief Maximum number of emulated event-flag groups that can exist concurrently.
#define OSAL_EMULATED_EVENT_FLAGS_POOL_SIZE 8U
#endif

namespace  // anonymous — internal to the including TU
{

static constexpr std::size_t emu_ef_bits_per_word = sizeof(std::size_t) * 8U;
static constexpr std::size_t emu_ef_active_word_count =
    (OSAL_EVENT_FLAGS_MAX_WAITERS + emu_ef_bits_per_word - 1U) / emu_ef_bits_per_word;

static constexpr std::size_t emu_ef_active_word_mask(std::size_t word_index) noexcept
{
    const std::size_t first_slot = word_index * emu_ef_bits_per_word;
    if ((first_slot + emu_ef_bits_per_word) <= OSAL_EVENT_FLAGS_MAX_WAITERS)
    {
        return ~std::size_t{0};
    }

    const std::size_t remaining = OSAL_EVENT_FLAGS_MAX_WAITERS - first_slot;
    return (std::size_t{1} << remaining) - 1U;
}

static std::size_t emu_ef_first_set_bit(std::size_t word) noexcept
{
#if defined(__GNUC__) || defined(__clang__)
    return static_cast<std::size_t>(__builtin_ctzll(static_cast<unsigned long long>(word)));
#else
    std::size_t bit = 0U;
    while ((word & std::size_t{1}) == 0U)
    {
        word >>= 1U;
        ++bit;
    }
    return bit;
#endif
}

static std::size_t emu_ef_slot_word_index(std::size_t slot_index) noexcept
{
    return slot_index / emu_ef_bits_per_word;
}

static std::size_t emu_ef_slot_word_mask(std::size_t slot_index) noexcept
{
    return std::size_t{1} << (slot_index % emu_ef_bits_per_word);
}

struct emu_ef_waiter
{
    microsal::active_traits::semaphore_handle_t sem;           ///< Binary semaphore for this waiter.
    std::atomic_bool                            in_use;        ///< Slot is occupied by a waiting thread.
    std::atomic_bool                            wake_pending;  ///< A wake token is already pending for this waiter.
    std::atomic<microsal::event_bits_t>         wait_bits;
    std::atomic_bool                            wait_all;
};

struct emu_ef_obj
{
    microsal::active_traits::mutex_handle_t guard;                                  ///< Protects bits and waiter array.
    emu_ef_waiter                           waiters[OSAL_EVENT_FLAGS_MAX_WAITERS];  ///< Per-waiter semaphore slots.
    std::atomic<std::size_t>                active_waiter_words[emu_ef_active_word_count];
    std::atomic<microsal::event_bits_t>     bits;  ///< The flag bits.
};

static emu_ef_obj                 emu_ef_pool[OSAL_EMULATED_EVENT_FLAGS_POOL_SIZE]{};
static emu_slot_pool<emu_ef_pool> emu_ef_slots;

static bool emu_ef_waiter_matches(const emu_ef_waiter& waiter, microsal::event_bits_t bits) noexcept
{
    const microsal::event_bits_t relevant = bits & waiter.wait_bits;
    return waiter.wait_all ? (relevant == waiter.wait_bits) : (relevant != 0U);
}

static void emu_ef_mark_waiter_active(emu_ef_obj* ef, std::size_t slot_index) noexcept
{
    const std::size_t word_index = emu_ef_slot_word_index(slot_index);
    ef->active_waiter_words[word_index].fetch_or(emu_ef_slot_word_mask(slot_index), std::memory_order_release);
}

static void emu_ef_mark_waiter_inactive(emu_ef_obj* ef, std::size_t slot_index) noexcept
{
    const std::size_t word_index = emu_ef_slot_word_index(slot_index);
    ef->active_waiter_words[word_index].fetch_and(~emu_ef_slot_word_mask(slot_index), std::memory_order_release);
}

static microsal::result emu_ef_wake_matching_common(emu_ef_obj* ef, microsal::event_bits_t bits, bool isr) noexcept
{
    microsal::result status = microsal::ok();
    for (std::size_t word_index = 0U; word_index < emu_ef_active_word_count; ++word_index)
    {
        std::size_t active_slots =
            ef->active_waiter_words[word_index].load(std::memory_order_acquire) & emu_ef_active_word_mask(word_index);

        while (active_slots != 0U)
        {
            const std::size_t bit_index  = emu_ef_first_set_bit(active_slots);
            const std::size_t slot_index = (word_index * emu_ef_bits_per_word) + bit_index;
            auto&             waiter     = ef->waiters[slot_index];

            // Thread setters hold the guard used to reopen a waiter. Keep
            // the exchange on the ISR path, which runs without that guard.
            if (waiter.in_use.load(std::memory_order_acquire) && emu_ef_waiter_matches(waiter, bits) &&
                (isr || !waiter.wake_pending.load(std::memory_order_relaxed)) &&
                !waiter.wake_pending.exchange(true, std::memory_order_acq_rel))
            {
                const auto posted = isr ? osal_semaphore_give_isr(&waiter.sem) : osal_semaphore_give(&waiter.sem);
                if (!posted.ok())
                {
                    waiter.wake_pending.store(false, std::memory_order_release);
                    status = posted;
                }
            }

            active_slots &= (active_slots - 1U);
        }
    }
    return status;
}

static emu_ef_waiter* emu_ef_claim_waiter_slot(emu_ef_obj* ef, std::size_t& slot_index) noexcept
{
    for (std::size_t word_index = 0U; word_index < emu_ef_active_word_count; ++word_index)
    {
        const std::size_t valid_mask = emu_ef_active_word_mask(word_index);
        const std::size_t active     = ef->active_waiter_words[word_index].load(std::memory_order_acquire) & valid_mask;
        const std::size_t free_slots = (~active) & valid_mask;
        if (free_slots == 0U)
        {
            continue;
        }

        const std::size_t bit_index = emu_ef_first_set_bit(free_slots);
        slot_index                  = (word_index * emu_ef_bits_per_word) + bit_index;
        return &ef->waiters[slot_index];
    }

    return nullptr;
}

static void emu_ef_release_waiter(emu_ef_obj* ef, emu_ef_waiter* waiter) noexcept
{
    const std::size_t slot_index = static_cast<std::size_t>(waiter - ef->waiters);
    waiter->wake_pending.store(false, std::memory_order_relaxed);
    waiter->in_use.store(false, std::memory_order_release);
    emu_ef_mark_waiter_inactive(ef, slot_index);
}

// Shared timed-wait path for wait_any and wait_all.
static microsal::result emu_ef_wait(emu_ef_obj* ef, microsal::event_bits_t wait_bits, microsal::event_bits_t* actual,
                                    bool clear_on_exit, bool all, microsal::tick_t timeout) noexcept
{
    if (actual != nullptr)
    {
        *actual = 0U;
    }
    if (wait_bits == 0U)
    {
        return microsal::error_code::invalid_argument;
    }
    auto consume_match = [=]() -> bool
    {
        auto bits = ef->bits.load(std::memory_order_acquire) & wait_bits;
        if (all ? bits != wait_bits : bits == 0U)
        {
            return false;
        }
        if (clear_on_exit)
        {
            // The guard excludes other clearers. Include any ISR posts up to the actual clear.
            bits = ef->bits.fetch_and(~wait_bits, std::memory_order_acq_rel) & wait_bits;
        }
        if (actual != nullptr)
        {
            *actual = bits;
        }
        return true;
    };
    // ------- Quick check under lock ---------------------------------------
    // Registration and retries share the caller's original budget.
    const emu_deadline deadline{timeout};
    if (const auto locked = osal_mutex_lock(&ef->guard, timeout); !locked.ok())
    {
        return locked;
    }
    if (consume_match())
    {
        microsal::detail::require_ownership(osal_mutex_unlock(&ef->guard));
        return microsal::ok();
    }

    if (timeout == microsal::NO_WAIT)
    {
        microsal::detail::require_ownership(osal_mutex_unlock(&ef->guard));
        return microsal::error_code::would_block;
    }

    // ------- Claim a waiter slot ------------------------------------------
    std::size_t    my_slot_index = 0U;
    emu_ef_waiter* my_slot       = emu_ef_claim_waiter_slot(ef, my_slot_index);
    if (my_slot == nullptr)
    {
        microsal::detail::require_ownership(osal_mutex_unlock(&ef->guard));
        return microsal::error_code::out_of_resources;
    }

    if (const auto drained = osal_semaphore_try_take(&my_slot->sem);
        !drained.ok() && drained != microsal::error_code::would_block && drained != microsal::error_code::timeout)
    {
        microsal::detail::require_ownership(osal_mutex_unlock(&ef->guard));
        return drained;
    }
    my_slot->wait_bits = wait_bits;
    my_slot->wait_all  = all;
    my_slot->wake_pending.store(false, std::memory_order_relaxed);
    my_slot->in_use.store(true, std::memory_order_release);
    emu_ef_mark_waiter_active(ef, my_slot_index);

    // Catch bits that were set from ISR after the initial quick-check but
    // before the waiter was fully registered.
    if (consume_match())
    {
        emu_ef_release_waiter(ef, my_slot);
        microsal::detail::require_ownership(osal_mutex_unlock(&ef->guard));
        return microsal::ok();
    }
    microsal::detail::require_ownership(osal_mutex_unlock(&ef->guard));

    // ------- Blocking loop ------------------------------------------------
    for (;;)
    {
        auto remaining = deadline.remaining();
        if (remaining == microsal::NO_WAIT)
        {
            emu_ef_release_waiter(ef, my_slot);
            return microsal::error_code::timeout;
        }

        // Block until set() or timeout.
        const auto taken = osal_semaphore_take(&my_slot->sem, remaining);
        if (!taken.ok())
        {
            emu_ef_release_waiter(ef, my_slot);
            return taken;
        }

        // Reacquisition shares the original deadline. An expired budget
        // still allows an immediate check of the wake that just arrived.
        remaining = deadline.remaining();
        if (const auto locked = osal_mutex_lock(&ef->guard, remaining); !locked.ok())
        {
            emu_ef_release_waiter(ef, my_slot);
            if (remaining == microsal::NO_WAIT && locked == microsal::error_code::would_block)
            {
                return microsal::error_code::timeout;
            }
            return locked;
        }
        if (consume_match())
        {
            emu_ef_release_waiter(ef, my_slot);
            microsal::detail::require_ownership(osal_mutex_unlock(&ef->guard));
            return microsal::ok();
        }

        // Coalesce repeated matching set()/set_isr() calls into a single token,
        // but reopen the waiter before sleeping again. Re-check once after the
        // reopen to avoid missing an ISR set that arrived while the token was held.
        my_slot->wake_pending.store(false, std::memory_order_release);
        if (consume_match())
        {
            emu_ef_release_waiter(ef, my_slot);
            microsal::detail::require_ownership(osal_mutex_unlock(&ef->guard));
            return microsal::ok();
        }
        microsal::detail::require_ownership(osal_mutex_unlock(&ef->guard));

        // Not matched — check deadline again on next iteration.
    }
}

}  // anonymous namespace

// --- public extern "C" functions -------------------------------------------

microsal::result osal_event_flags_create(microsal::active_traits::event_flags_handle_t* handle) noexcept
{
    if (!handle) [[unlikely]]
    {
        return microsal::error_code::invalid_argument;
    }

    auto* ef = emu_ef_slots.acquire();
    if (!ef)
    {
        return microsal::error_code::out_of_resources;
    }

    ef->bits.store(0U, std::memory_order_relaxed);
    for (auto& active_word : ef->active_waiter_words)
    {
        active_word.store(0U, std::memory_order_relaxed);
    }
    for (auto& w : ef->waiters)
    {
        w.in_use.store(false, std::memory_order_relaxed);
        w.wake_pending.store(false, std::memory_order_relaxed);
        w.wait_bits = 0U;
        w.wait_all  = false;
    }

    // Create the internal guard mutex (non-recursive).
    if (!osal_mutex_create(&ef->guard, false).ok())
    {
        emu_ef_slots.release(ef);
        return microsal::error_code::out_of_resources;
    }

    // Pre-create binary semaphores for each waiter slot.
    for (std::size_t i = 0U; i < OSAL_EVENT_FLAGS_MAX_WAITERS; ++i)
    {
        if (!osal_semaphore_create(&ef->waiters[i].sem, 0U, 1U).ok())
        {
            // Cleanup already-created semaphores.
            for (std::size_t j = 0U; j < i; ++j)
            {
                microsal::detail::report_unchecked_failure("creation rollback",
                                                           osal_semaphore_destroy(&ef->waiters[j].sem));
            }
            microsal::detail::report_unchecked_failure("creation rollback", osal_mutex_destroy(&ef->guard));
            emu_ef_slots.release(ef);
            return microsal::error_code::out_of_resources;
        }
    }

    handle->native = ef;
    return microsal::ok();
}

microsal::result osal_event_flags_destroy(microsal::active_traits::event_flags_handle_t* handle) noexcept
{
    if (!handle || !handle->native) [[unlikely]]
    {
        return microsal::ok();
    }
    auto* ef = static_cast<emu_ef_obj*>(handle->native);

    for (auto& w : ef->waiters)
    {
        if (w.sem.native)
        {
            if (const auto result = osal_semaphore_destroy(&w.sem); !result.ok())
            {
                return result;
            }
        }
    }
    if (ef->guard.native)
    {
        if (const auto result = osal_mutex_destroy(&ef->guard); !result.ok())
        {
            return result;
        }
    }
    emu_ef_slots.release(ef);
    handle->native = nullptr;
    return microsal::ok();
}

// Wakes only the waiters whose predicates can be satisfied by the
// updated bit state.
microsal::result osal_event_flags_set(microsal::active_traits::event_flags_handle_t* handle,
                                      microsal::event_bits_t                         bits) noexcept
{
    if (!handle || !handle->native) [[unlikely]]
    {
        return microsal::error_code::not_initialized;
    }
    auto* ef = static_cast<emu_ef_obj*>(handle->native);
    if (const auto locked = osal_mutex_lock(&ef->guard, microsal::WAIT_FOREVER); !locked.ok())
    {
        return locked;
    }
    const microsal::event_bits_t updated_bits = ef->bits.fetch_or(bits, std::memory_order_acq_rel) | bits;
    const auto                   notified     = emu_ef_wake_matching_common(ef, updated_bits, false);
    const auto                   unlocked     = osal_mutex_unlock(&ef->guard);
    return notified.ok() ? unlocked : notified;
}

microsal::result osal_event_flags_clear(microsal::active_traits::event_flags_handle_t* handle,
                                        microsal::event_bits_t                         bits) noexcept
{
    if (!handle || !handle->native) [[unlikely]]
    {
        return microsal::error_code::not_initialized;
    }
    auto* ef = static_cast<emu_ef_obj*>(handle->native);
    if (const auto locked = osal_mutex_lock(&ef->guard, microsal::WAIT_FOREVER); !locked.ok())
    {
        return locked;
    }
    const emu_scoped_unlock release{ef->guard};
    (void)ef->bits.fetch_and(~bits, std::memory_order_acq_rel);
    return microsal::ok();
}

microsal::event_bits_t osal_event_flags_get(const microsal::active_traits::event_flags_handle_t* handle) noexcept
{
    if (!handle || !handle->native) [[unlikely]]
    {
        return 0U;
    }
    return static_cast<const emu_ef_obj*>(handle->native)->bits.load(std::memory_order_acquire);
}

microsal::result osal_event_flags_wait_any(microsal::active_traits::event_flags_handle_t* handle,
                                           microsal::event_bits_t wait_bits, microsal::event_bits_t* actual,
                                           bool clear_on_exit, microsal::tick_t timeout) noexcept
{
    if (!handle || !handle->native) [[unlikely]]
    {
        return microsal::error_code::not_initialized;
    }
    return emu_ef_wait(static_cast<emu_ef_obj*>(handle->native), wait_bits, actual, clear_on_exit, false, timeout);
}

microsal::result osal_event_flags_wait_all(microsal::active_traits::event_flags_handle_t* handle,
                                           microsal::event_bits_t wait_bits, microsal::event_bits_t* actual,
                                           bool clear_on_exit, microsal::tick_t timeout) noexcept
{
    if (!handle || !handle->native) [[unlikely]]
    {
        return microsal::error_code::not_initialized;
    }
    return emu_ef_wait(static_cast<emu_ef_obj*>(handle->native), wait_bits, actual, clear_on_exit, true, timeout);
}

// Backends without `has_isr_event_flags == true` reject this call with
// `error_code::not_supported` rather than silently degrading the wakeup semantics.
microsal::result osal_event_flags_set_isr(microsal::active_traits::event_flags_handle_t* handle,
                                          microsal::event_bits_t                         bits) noexcept
{
    if (!handle || !handle->native) [[unlikely]]
    {
        return microsal::error_code::not_initialized;
    }

    if constexpr (!microsal::capabilities<microsal::active_backend>::has_isr_event_flags)
    {
        return microsal::error_code::not_supported;
    }

    auto* ef = static_cast<emu_ef_obj*>(handle->native);

    const microsal::event_bits_t updated_bits = ef->bits.fetch_or(bits, std::memory_order_acq_rel) | bits;
    return emu_ef_wake_matching_common(ef, updated_bits, true);
}
