// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file osal_bus_backend_generic.hpp
/// @brief Generic micrOSAL channel backend (LCD implementation)
/// @details Provides the microsal::osal_bus specialisation for
///          microsal::bus_backend_generic.
///
///          Implementation uses only micrOSAL primitives:
///          - queue storage via the C queue ABI
///          - no dynamic allocation
///          - exact tick_t timeout forwarding
/// @ingroup osal_bus
#pragma once

#ifndef MICROSAL_BUS_DETAIL_OSAL_BUS_BACKEND_GENERIC_HPP
#define MICROSAL_BUS_DETAIL_OSAL_BUS_BACKEND_GENERIC_HPP

#include <microsal/bus/detail/osal_bus_fwd.hpp>
#include <microsal/error.hpp>
#include <microsal/queue.hpp>
#include <microsal/types.hpp>

#include <array>
#include <cstddef>
#include <cstdint>

namespace microsal
{

/// @brief Generic channel specialisation — queue backed by the micrOSAL C ABI.
/// @tparam T         Message type (trivially copyable + standard layout).
/// @tparam Capacity  Maximum number of buffered messages.
///
/// @details This specialisation owns its backing storage and calls the
///          osal_queue_* C functions directly so that @c tick_t timeouts
///          are forwarded verbatim without a ticks↔ms round-trip.
template<queue_element T, std::size_t Capacity>
    requires(Capacity > 0U)
class osal_bus<T, Capacity, bus_backend_generic>
{
public:
    using value_type                        = T;
    static constexpr std::size_t capacity   = Capacity;
    static constexpr std::size_t value_size = sizeof(T);

    /// @brief Creates a bounded channel using its compile-time backing storage.
    /// @details The queue is initialized during construction; use valid() to
    ///          detect backend initialization failure. Construct after OS startup.
    osal_bus() noexcept { valid_ = osal_queue_create(&handle_, storage_, value_size, Capacity).ok(); }

    /// @brief Destroys the channel and releases its backend queue when initialized.
    ~osal_bus() noexcept
    {
        if (valid_)
        {
            (void)osal_queue_destroy(&handle_);
            valid_ = false;
        }
    }

    /// @brief Copy construction is disabled because the channel owns queue storage.
    osal_bus(const osal_bus&) = delete;
    /// @brief Copy assignment is disabled because the channel owns queue storage.
    osal_bus& operator=(const osal_bus&) = delete;
    /// @brief Move construction is disabled because the backend queue refers to this object's storage.
    osal_bus(osal_bus&&) = delete;
    /// @brief Move assignment is disabled because the backend queue refers to this object's storage.
    osal_bus& operator=(osal_bus&&) = delete;

    /// @brief Reports whether backend queue initialization succeeded.
    /// @return @c true when send and receive operations can use the queue.
    [[nodiscard]] bool valid() const noexcept { return valid_; }

    /// @brief Attempts to enqueue an item without waiting.
    /// @param[in] item  Item copied into the channel if accepted.
    /// @return @c true if enqueued; @c false if invalid or full.
    bool try_send(const T& item) noexcept { return osal_queue_send(&handle_, &item, NO_WAIT).ok(); }

    /// @brief Enqueues an item, waiting up to the specified number of ticks.
    /// @param[in] item           Item copied into the channel if accepted.
    /// @param[in] timeout_ticks  Maximum wait; @c NO_WAIT polls and @c WAIT_FOREVER waits indefinitely.
    /// @return @c true if enqueued; @c false on timeout or another queue failure.
    bool send(const T& item, tick_t timeout_ticks = WAIT_FOREVER) noexcept
    {
        return osal_queue_send(&handle_, &item, timeout_ticks).ok();
    }

    /// @brief Attempts to dequeue an item without waiting.
    /// @param[out] out  Receives the item when one is available.
    /// @return @c true if an item was received; @c false if invalid or empty.
    bool try_receive(T& out) noexcept { return osal_queue_receive(&handle_, &out, NO_WAIT).ok(); }

    /// @brief Dequeues an item, waiting up to the specified number of ticks.
    /// @param[out] out           Receives the item when successful.
    /// @param[in]  timeout_ticks Maximum wait; @c NO_WAIT polls and @c WAIT_FOREVER waits indefinitely.
    /// @return @c true if an item was received; @c false on timeout or another queue failure.
    bool receive(T& out, tick_t timeout_ticks = WAIT_FOREVER) noexcept
    {
        return osal_queue_receive(&handle_, &out, timeout_ticks).ok();
    }

private:
    template<typename U, std::size_t MaxSignalSubscribers, std::size_t SignalPerSubCapacity, typename BackendTag>
    friend class osal_signal;

    /// @brief Discards queued entries before a subscriber slot is reused.
    void purge() noexcept
    {
        if (!valid_)
        {
            return;
        }

        std::array<std::byte, value_size> scratch{};
        while (osal_queue_receive(&handle_, scratch.data(), NO_WAIT).ok())
        {
        }
    }

    bool                          valid_{false};
    active_traits::queue_handle_t handle_{};
    alignas(T) std::uint8_t storage_[Capacity * sizeof(T)]{};
};

}  // namespace microsal

#endif  // MICROSAL_BUS_DETAIL_OSAL_BUS_BACKEND_GENERIC_HPP
