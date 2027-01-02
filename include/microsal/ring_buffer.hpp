// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file ring_buffer.hpp
/// @brief Compatibility include for the microUtil SPSC ring buffer.
#pragma once

#ifndef MICROSAL_RING_BUFFER_HPP
#define MICROSAL_RING_BUFFER_HPP

#include "detail/atomic_compat.hpp"
#include "concepts.hpp"
#include <microutil/ring_buffer.hpp>

namespace microsal
{
/// @brief Fixed-capacity SPSC ring buffer provided by microUtil.
/// @tparam T Element type copied into and out of the queue.
/// @tparam N Number of usable slots.
template<ring_buffer_element T, std::size_t N>
    requires positive_extent<N>
using ring_buffer = microutil::ring_buffer<T, N>;
}  // namespace microsal

#endif  // MICROSAL_RING_BUFFER_HPP
