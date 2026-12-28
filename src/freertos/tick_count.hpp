// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <limits>
#include <type_traits>

namespace osal::detail
{
// Interpret the kernel's signed overflow count as its unsigned bit pattern.
// For narrow pairs, serialize sampling and update, reading at least once per combined period.
template<typename Tick, typename Overflow>
constexpr std::uint64_t freertos_ticks(Tick ticks, Overflow wraps, std::uint64_t previous) noexcept
{
    using counter           = std::make_unsigned_t<Overflow>;
    constexpr auto low_bits = std::numeric_limits<Tick>::digits;
    constexpr auto bits     = low_bits + std::numeric_limits<counter>::digits;
    const auto     sample   = (static_cast<std::uint64_t>(static_cast<counter>(wraps)) << low_bits) | ticks;
    if constexpr (bits < 64)
    {
        constexpr auto mask = (std::uint64_t{1} << bits) - 1U;
        return previous + ((sample - previous) & mask);
    }
    return sample;
}
}  // namespace osal::detail
