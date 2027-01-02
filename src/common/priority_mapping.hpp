// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file priority_mapping.hpp
/// @brief Shared OSAL <-> native priority level arithmetic for query-capable backends.
/// @details Backends map the OSAL range [PRIORITY_LOWEST, PRIORITY_HIGHEST] onto a
///          contiguous native range of @p steps + 1 levels.  Step 0 is the least
///          urgent native level and step @p steps the most urgent one; each backend
///          converts the step to its own numbering (for example Zephyr inverts it).
///
///          The forward map floors, so several OSAL priorities share one native
///          level when the native range is narrower than 256 values.  The reverse
///          map returns the smallest OSAL priority of a level, which makes
///          `set_priority(get_priority())` an exact no-op for every native range
///          of up to 256 levels.
#pragma once

#ifndef MICROSAL_SRC_COMMON_PRIORITY_MAPPING_HPP
#define MICROSAL_SRC_COMMON_PRIORITY_MAPPING_HPP

#include <microsal/types.hpp>

#include <cstdint>

namespace microsal::detail
{
/// @brief Clamps an OSAL priority to [PRIORITY_LOWEST, PRIORITY_HIGHEST].
[[nodiscard]] constexpr priority_t clamp_osal_priority(priority_t priority) noexcept
{
    if (priority < PRIORITY_LOWEST)
    {
        return PRIORITY_LOWEST;
    }
    if (priority > PRIORITY_HIGHEST)
    {
        return PRIORITY_HIGHEST;
    }
    return priority;
}

/// @brief Maps an OSAL priority to a native step in [0, steps]; out-of-range input is clamped.
[[nodiscard]] constexpr int osal_priority_to_step(priority_t priority, int steps) noexcept
{
    if (steps <= 0)
    {
        return 0;
    }
    const auto clamped = static_cast<std::int64_t>(clamp_osal_priority(priority));
    return static_cast<int>((clamped * steps) / PRIORITY_HIGHEST);
}

/// @brief Returns the smallest OSAL priority whose forward mapping is @p step.
/// @details Uses ceil(step * 255 / steps), so the result maps back to @p step whenever
///          @p steps <= 255.  A step outside [0, steps] is clamped first.
[[nodiscard]] constexpr priority_t step_to_osal_priority(int step, int steps) noexcept
{
    if (steps <= 0)
    {
        return PRIORITY_NORMAL;
    }
    if (step < 0)
    {
        step = 0;
    }
    else if (step > steps)
    {
        step = steps;
    }
    const std::int64_t numerator = static_cast<std::int64_t>(step) * PRIORITY_HIGHEST;
    return static_cast<priority_t>((numerator + steps - 1) / steps);
}

static_assert(step_to_osal_priority(4, 14) == 73, "ceil(4 * 255 / 14)");
static_assert(osal_priority_to_step(step_to_osal_priority(4, 14), 14) == 4, "level 4 round trip");
static_assert(osal_priority_to_step(300, 14) == 14, "values above HIGHEST clamp");
static_assert(osal_priority_to_step(-5, 14) == 0, "values below LOWEST clamp");
}  // namespace microsal::detail

#endif  // MICROSAL_SRC_COMMON_PRIORITY_MAPPING_HPP
