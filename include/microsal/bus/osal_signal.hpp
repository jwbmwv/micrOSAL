// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file osal_signal.hpp
/// @brief Typed, fixed-capacity pub/sub topic (LCD and premium)
/// @details Provides microsal::osal_signal<T, MaxSubscribers, PerSubCapacity, BackendTag>
///          — the primary user-facing pub/sub abstraction.
///
///          LCD semantics are available on every backend:
///          @code
///          microsal::osal_signal<std::uint32_t, 4, 8> topic;
///
///          microsal::subscriber_id sub{microsal::invalid_subscriber_id};
///          topic.subscribe(sub);
///
///          topic.publish(42U);
///
///          std::uint32_t val{};
///          topic.try_receive(sub, val);  // val == 42
///
///          topic.unsubscribe(sub);
///          @endcode
///
///          For premium features (observers, zero-copy, routing) see
///          @c osal_signal_premium.hpp.
///
/// @ingroup osal_bus
#pragma once

#ifndef MICROSAL_BUS_OSAL_SIGNAL_HPP
#define MICROSAL_BUS_OSAL_SIGNAL_HPP

#include <microsal/bus/detail/osal_signal_backend_generic.hpp>
#include <microsal/bus/detail/osal_signal_backend_zephyr.hpp>
#include <microsal/bus/detail/osal_signal_backend_delegated.hpp>
#include <microsal/bus/detail/osal_signal_backend_mock.hpp>

namespace microsal
{

/// @defgroup osal_signal OSAL Topic (Pub/Sub)
/// @brief Typed, zero-allocation pub/sub topics with a per-subscriber queue model.
/// @{

// ---------------------------------------------------------------------------
// Primary template — intentionally incomplete
// ---------------------------------------------------------------------------

/// @brief Typed, fixed-capacity pub/sub topic.
/// @tparam T               Message type (trivially copyable + standard layout).
/// @tparam MaxSubscribers  Compile-time maximum number of concurrent subscribers.
/// @tparam PerSubCapacity  Depth of each subscriber's receive queue.
/// @tparam BackendTag      Backend implementation (defaults to MICROSAL_DEFAULT_BACKEND_TAG).
///
/// @details Specialisations are provided via the backend headers included by
///          this header. An unsupported BackendTag produces an "incomplete
///          type" compile error — choose a supported backend tag.
///
///          LCD API:
///          | Method                    | Semantics                                     |
///          |---------------------------|-----------------------------------------------|
///          | subscribe(id)             | Allocates a subscriber slot; returns its id.  |
///          | unsubscribe(id)           | Releases the slot.                            |
///          | publish(msg)              | Fans out to all active subscriber queues.     |
///          | try_receive(id, out)      | Non-blocking dequeue from subscriber queue.   |
///          | receive(id, out, timeout) | Blocking dequeue with optional timeout.       |
///          | subscriber_count()        | Current number of active subscribers.         |
template<typename T, std::size_t MaxSubscribers, std::size_t PerSubCapacity,
         typename BackendTag>
class osal_signal;  // intentionally incomplete — specialised per backend

/// @} // osal_signal

}  // namespace microsal

// ---------------------------------------------------------------------------
// Signal backend specialisations are included above so this header provides
// the complete topic interface without pulling in delegated/mock channel-only
// specialisations.
// ---------------------------------------------------------------------------

#endif  // MICROSAL_BUS_OSAL_SIGNAL_HPP
