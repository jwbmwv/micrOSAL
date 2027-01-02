// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file tick_extender.hpp
/// @brief Lock-free 64-bit extension of a 16- or 32-bit kernel tick counter.
/// @details Kernels such as ThreadX, Micrium, ChibiOS and CMSIS-RTOS expose a tick
///          counter that wraps (a 32-bit counter at 1 kHz wraps after about 49.7 days).
///          tick_extender counts the half periods of that counter (changes of its top
///          bit) in a 32-bit atomic, so it needs no lock and may be read from threads and
///          ISRs alike.
///
///          The extended count is exact provided a read completes at least once in every
///          half period of the native counter, 2^(N-1) ticks for an N-bit counter, starting
///          from boot. A longer gap loses whole wraps and can make the count go backwards.
///          Native clock resets or adjustments are unsupported; only natural counter
///          rollover is extended. A 64-bit counter passes through unchanged.
#pragma once

#ifndef MICROSAL_SRC_COMMON_TICK_EXTENDER_HPP
#define MICROSAL_SRC_COMMON_TICK_EXTENDER_HPP

#include <microutil/timing.hpp>

#include <atomic>
#include <cstdint>
#include <limits>
#include <type_traits>

namespace microsal::detail
{
/// @brief Extends a native tick counter of type @p NativeTick to 64 bits.
template<typename NativeTick>
class tick_extender
{
    static_assert(std::is_unsigned_v<NativeTick>, "the native tick counter must be unsigned");

public:
    /// @brief Bits in the native counter.
    static constexpr int native_bits = std::numeric_limits<NativeTick>::digits;
    static_assert(native_bits == 16 || native_bits == 32 || native_bits == 64,
                  "the native tick counter must be 16, 32 or 64 bits wide");

    /// @brief Samples the native counter and returns its extended value.
    /// @param read_native Callable returning the current native tick count.
    /// @return Ticks since boot; the low @c native_bits bits equal the sample.
    template<typename ReadNative>
    [[nodiscard]] std::uint64_t now(ReadNative&& read_native) noexcept
    {
        if constexpr (native_bits == 64)
        {
            return static_cast<std::uint64_t>(read_native());
        }
        else
        {
            for (;;)
            {
                std::uint32_t seen   = half_periods_.load(std::memory_order_acquire);
                const auto    sample = static_cast<NativeTick>(read_native());
                // A concurrent advance means the sample may lie beyond seen + 1 half periods.
                if (half_periods_.load(std::memory_order_acquire) != seen)
                {
                    continue;
                }
                std::uint32_t half = seen;
                if (((seen ^ static_cast<std::uint32_t>(sample >> (native_bits - 1))) & 1U) != 0U)
                {
                    half = seen + 1U;
                    // Failure means another reader has already recorded this half period.
                    (void)half_periods_.compare_exchange_strong(seen, half, std::memory_order_acq_rel,
                                                                std::memory_order_acquire);
                }
                return (static_cast<std::uint64_t>(half >> 1U) << native_bits) | static_cast<std::uint64_t>(sample);
            }
        }
    }

private:
    std::atomic<std::uint32_t> half_periods_{0U};
};

/// @brief Converts @p ticks at @p tick_hz to whole milliseconds, saturating at INT64_MAX.
/// @details A @p tick_hz of 0 is treated as 1 kHz.
[[nodiscard]] constexpr std::int64_t ticks_to_ms(std::uint64_t ticks, std::uint64_t tick_hz) noexcept
{
    constexpr auto max_ms = std::numeric_limits<std::int64_t>::max();
    const auto     hz     = tick_hz == 0U ? 1'000U : tick_hz;
    const auto     ms     = microutil::ticks_to_ms(ticks, hz);
    return ms > static_cast<std::uint64_t>(max_ms) ? max_ms : static_cast<std::int64_t>(ms);
}

// 2^56 ticks at 160 MHz: a naive ticks * 1000 would overflow 64 bits.
static_assert(ticks_to_ms(1ULL << 56U, 160'000'000U) == 450'359'962'737, "exact for any 64-bit count");
}  // namespace microsal::detail

#endif  // MICROSAL_SRC_COMMON_TICK_EXTENDER_HPP
