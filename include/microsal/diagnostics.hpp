// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

#pragma once

#ifndef MICROSAL_DIAGNOSTICS_HPP
#define MICROSAL_DIAGNOSTICS_HPP

#include "detail/atomic_compat.hpp"
#include "error.hpp"
#include <array>
#include <cstddef>
#include <cstdint>

namespace microsal
{

/// @brief True when diagnostic counters are compiled in.
/// @details Selected by @c OSAL_CFG_DIAGNOSTICS: undefined or 0 is off, 1 is on
///          (requires lock-free uint32 atomics) and 2 is automatic (on only when
///          uint32 atomics are always lock-free).
#if !defined(OSAL_CFG_DIAGNOSTICS) || OSAL_CFG_DIAGNOSTICS == 0
inline constexpr bool diagnostics_enabled = false;
#elif OSAL_CFG_DIAGNOSTICS == 1
static_assert(std::atomic<std::uint32_t>::is_always_lock_free,
              "Diagnostics require lock-free uint32 atomics; select OSAL_DIAGNOSTICS=AUTO or OFF.");
inline constexpr bool diagnostics_enabled = true;
#elif OSAL_CFG_DIAGNOSTICS == 2
inline constexpr bool diagnostics_enabled = std::atomic<std::uint32_t>::is_always_lock_free;
#else
#error "OSAL_CFG_DIAGNOSTICS must be 0 (off), 1 (on) or 2 (automatic); omit it for off."
#endif

/// Independently sampled gauges and modulo-2^32 operation counters.
struct diagnostic_snapshot
{
    std::uint32_t capacity{};    ///< Configured resource capacity, or zero when not applicable.
    std::uint32_t in_use{};      ///< Current number of acquired resources.
    std::uint32_t high_water{};  ///< Maximum observed in-use count or backlog.
    std::uint32_t attempts{};    ///< Number of recorded operations, modulo 2^32.
    std::uint32_t successes{};   ///< Number of successful recorded operations, modulo 2^32.
    std::uint32_t failures{};    ///< Number of failed recorded operations, modulo 2^32.
    std::uint32_t contention{};  ///< Number of recorded contention events, modulo 2^32.
    std::uint32_t drops{};       ///< Number of recorded drops, modulo 2^32.
    std::uint32_t backlog{};     ///< Current queued work or messages.
};

enum class diagnostic_resource : std::size_t
{
    mutex,
    semaphore,
    queue,
    thread,
    timer,
    work_queue,
    emulated_memory_pool,
    emulated_work_queue,
    count
};

namespace detail
{

template<bool Enabled>
class diagnostic_counters_impl;

template<>
class diagnostic_counters_impl<true>
{
public:
    /// @brief Records one operation outcome.
    /// @param[in] status  Operation result; success is determined by @c status.ok().
    void attempt(result status) noexcept
    {
        attempts_.fetch_add(1U, std::memory_order_relaxed);
        (status.ok() ? successes_ : failures_).fetch_add(1U, std::memory_order_relaxed);
    }

    /// @brief Increments the current in-use gauge and updates its high-water mark.
    void acquire() noexcept
    {
        const auto current = in_use_.fetch_add(1U, std::memory_order_relaxed) + 1U;
        raise_high_water(current);
    }

    /// @brief Decrements the current in-use gauge when it is nonzero.
    void release() noexcept
    {
        auto current = in_use_.load(std::memory_order_relaxed);
        while (current != 0U && !in_use_.compare_exchange_weak(current, current - 1U, std::memory_order_relaxed))
        {
        }
    }

    /// @brief Sets the configured capacity gauge.
    /// @param[in] capacity  Capacity to report.
    void set_capacity(std::uint32_t capacity) noexcept { capacity_.store(capacity, std::memory_order_relaxed); }
    /// @brief Records one dropped item.
    void dropped() noexcept { drops_.fetch_add(1U, std::memory_order_relaxed); }
    /// @brief Records one contention event.
    void contended() noexcept { contention_.fetch_add(1U, std::memory_order_relaxed); }
    /// @brief Sets the current backlog gauge and updates its high-water mark.
    /// @param[in] backlog  Backlog to report.
    void set_backlog(std::uint32_t backlog) noexcept
    {
        backlog_.store(backlog, std::memory_order_relaxed);
        raise_high_water(backlog);
    }

    /// @brief Samples all counters and gauges independently.
    /// @return A weakly consistent snapshot; individual values may reflect different instants.
    [[nodiscard]] diagnostic_snapshot snapshot() const noexcept
    {
        return {capacity_.load(std::memory_order_relaxed),   in_use_.load(std::memory_order_relaxed),
                high_water_.load(std::memory_order_relaxed), attempts_.load(std::memory_order_relaxed),
                successes_.load(std::memory_order_relaxed),  failures_.load(std::memory_order_relaxed),
                contention_.load(std::memory_order_relaxed), drops_.load(std::memory_order_relaxed),
                backlog_.load(std::memory_order_relaxed)};
    }

private:
    /// @brief Raises the high-water gauge using a relaxed compare-exchange loop.
    /// @param[in] current  Candidate value to preserve if it exceeds the observed maximum.
    void raise_high_water(std::uint32_t current) noexcept
    {
        auto previous = high_water_.load(std::memory_order_relaxed);
        while (previous < current && !high_water_.compare_exchange_weak(previous, current, std::memory_order_relaxed))
        {
        }
    }

    std::atomic<std::uint32_t> capacity_{0}, in_use_{0}, high_water_{0};
    std::atomic<std::uint32_t> attempts_{0}, successes_{0}, failures_{0};
    std::atomic<std::uint32_t> contention_{0}, drops_{0}, backlog_{0};
};

template<>
class diagnostic_counters_impl<false>
{
public:
    void                              attempt(result) noexcept {}
    void                              acquire() noexcept {}
    void                              release() noexcept {}
    void                              set_capacity(std::uint32_t) noexcept {}
    void                              dropped() noexcept {}
    void                              contended() noexcept {}
    void                              set_backlog(std::uint32_t) noexcept {}
    [[nodiscard]] diagnostic_snapshot snapshot() const noexcept { return {}; }
};

template<bool Enabled>
struct diagnostic_resource_storage;

template<>
struct diagnostic_resource_storage<true>
{
    static diagnostic_counters_impl<true>& get(std::size_t index) noexcept { return resources[index]; }

    inline static std::array<diagnostic_counters_impl<true>, static_cast<std::size_t>(diagnostic_resource::count)>
        resources{};
};

template<>
struct diagnostic_resource_storage<false>
{
    static diagnostic_counters_impl<false>& get(std::size_t) noexcept
    {
        static diagnostic_counters_impl<false> disabled;
        return disabled;
    }
};

}  // namespace detail

/// @brief Thread-safe, allocation-free counters and gauges for one resource.
/// @details When diagnostics are disabled, the counter is empty and snapshots
///          are zeroed. AUTO mode enables counters only for lock-free uint32 atomics.
using diagnostic_counters = detail::diagnostic_counters_impl<diagnostics_enabled>;

/// @brief Returns process-wide resource lifetime gauges for a diagnostic resource.
/// @param[in] resource  Resource category; must be a value other than @c count.
/// @return Mutable counters with static lifetime for the selected category.
/// @note Built-in OSAL operations do not update this object's per-operation counters.
[[nodiscard]] inline diagnostic_counters& diagnostics(diagnostic_resource resource) noexcept
{
    return detail::diagnostic_resource_storage<diagnostics_enabled>::get(static_cast<std::size_t>(resource));
}

}  // namespace microsal

#endif  // MICROSAL_DIAGNOSTICS_HPP
