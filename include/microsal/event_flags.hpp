// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file event_flags.hpp
/// @brief OSAL event flags group — native or emulated
/// @details Provides microsal::event_flags for inter-task synchronisation using a
///          32-bit storage word. Only bits in EVENT_BITS_MASK are usable.
///
///          Native mode (FreeRTOS, Zephyr, ThreadX, PX5, Micrium, ChibiOS,
///          embOS, CMSIS-RTOS2 — has_native_event_flags == true):
///          - Uses the RTOS event group / event flags API directly.
///
///          Emulated mode (all other backends):
///          - Uses shared synchronization primitives and waiter storage.
///
///          Bits are numbered 0 (LSB) to EVENT_BITS_MAX-1.
/// @ingroup osal_event_flags
#pragma once

#ifndef MICROSAL_EVENT_FLAGS_HPP
#define MICROSAL_EVENT_FLAGS_HPP

#include "backends.hpp"
#include "clock.hpp"
#include "detail/failure_policy.hpp"
#include "error.hpp"
#include "types.hpp"
#include <cstdint>

OSAL_DETAIL_C_LINKAGE_WARNING_DISABLE
extern "C"
{
    /// @brief Create an event-flags group with all bits clear.
    /// @param[out] handle Handle storage to initialise.
    /// @return The backend result; consult its error code if creation fails.
    microsal::result osal_event_flags_create(microsal::active_traits::event_flags_handle_t* handle) noexcept;

    /// @brief Destroy an event-flags group.
    /// @param[in,out] handle Handle to destroy.
    /// @return The backend result; consult its error code if destruction fails.
    microsal::result osal_event_flags_destroy(microsal::active_traits::event_flags_handle_t* handle) noexcept;

    /// @brief Sets bits via OR.
    /// @param[in,out] handle Initialised event-flags handle.
    /// @param[in]     bits   Bits to set.
    /// @return The backend result; consult its error code if the operation fails.
    microsal::result osal_event_flags_set(microsal::active_traits::event_flags_handle_t* handle,
                                          microsal::event_bits_t                         bits) noexcept;

    /// @brief Clears bits.
    /// @param[in,out] handle Initialised event-flags handle.
    /// @param[in]     bits   Bits to clear.
    /// @return The backend result; consult its error code if the operation fails.
    microsal::result osal_event_flags_clear(microsal::active_traits::event_flags_handle_t* handle,
                                            microsal::event_bits_t                         bits) noexcept;

    /// @brief Returns current flag bits without waiting.
    /// @param[in] handle Initialised event-flags handle.
    /// @return Snapshot of the current event bits.
    microsal::event_bits_t osal_event_flags_get(const microsal::active_traits::event_flags_handle_t* handle) noexcept;

    /// @brief Waits until any of the requested bits are set.
    /// @param[in,out] handle        Initialised event-flags handle.
    /// @param[in]     wait_bits     Bits whose presence is tested.
    /// @param[out]    actual        Receives the observed bits.
    /// @param[in]     clear_on_exit Whether matched bits are cleared before return.
    /// @param[in]     timeout       Maximum wait in ticks; WAIT_FOREVER waits indefinitely.
    /// @return The backend result; consult its error code for timeout or other failures.
    // NOLINTNEXTLINE(readability-inconsistent-declaration-parameter-name)
    microsal::result osal_event_flags_wait_any(microsal::active_traits::event_flags_handle_t* handle,
                                               microsal::event_bits_t wait_bits, microsal::event_bits_t* actual,
                                               bool clear_on_exit, microsal::tick_t timeout) noexcept;

    /// @brief Waits until ALL of the requested bits are set.
    /// @param[in,out] handle        Initialised event-flags handle.
    /// @param[in]     wait_bits     Bits that must all be present.
    /// @param[out]    actual        Receives the observed bits.
    /// @param[in]     clear_on_exit Whether matched bits are cleared before return.
    /// @param[in]     timeout       Maximum wait in ticks; WAIT_FOREVER waits indefinitely.
    /// @return The backend result; consult its error code for timeout or other failures.
    // NOLINTNEXTLINE(readability-inconsistent-declaration-parameter-name)
    microsal::result osal_event_flags_wait_all(microsal::active_traits::event_flags_handle_t* handle,
                                               microsal::event_bits_t wait_bits, microsal::event_bits_t* actual,
                                               bool clear_on_exit, microsal::tick_t timeout) noexcept;

    /// @brief Set bits from interrupt context on capable backends.
    /// @param[in,out] handle Initialised event-flags handle.
    /// @param[in]     bits   Bits to set.
    /// @return The backend result; consult its error code if the operation fails.
    microsal::result osal_event_flags_set_isr(microsal::active_traits::event_flags_handle_t* handle,
                                              microsal::event_bits_t                         bits) noexcept;

}  // extern "C"
OSAL_DETAIL_C_LINKAGE_WARNING_RESTORE

namespace microsal
{

namespace detail
{
// Some native waits report the entire group or return timeout for a poll.
// Keep the same observable result in the C++ API and the C bridge.
inline result wait_event_flags(active_traits::event_flags_handle_t* handle, event_bits_t bits, event_bits_t* actual,
                               bool clear_on_exit, tick_t timeout, bool all) noexcept
{
    event_bits_t observed{};
    result       status = error_code::invalid_argument;
    if (bits != 0U && (bits & ~EVENT_BITS_MASK) == 0U)
    {
        status = all ? osal_event_flags_wait_all(handle, bits, &observed, clear_on_exit, timeout)
                     : osal_event_flags_wait_any(handle, bits, &observed, clear_on_exit, timeout);
    }
    if (actual != nullptr)
    {
        *actual = status.ok() ? (observed & bits) : 0U;
    }
    return timeout == NO_WAIT && status == error_code::timeout ? result{error_code::would_block} : status;
}
}  // namespace detail

/// @defgroup osal_event_flags OSAL Event Flags
/// @brief 32-bit event flag group for inter-task signalling.
/// @{

/// @brief OSAL event flag group.
/// @details Use EVENT_BITS_MASK for the usable bits. FreeRTOS rejects masks
///          containing reserved bits with error_code::invalid_argument.
///          Uses native RTOS event group where available; emulates otherwise.
///          Blocking waits are thread-context operations. Use set_isr() only
///          when the active backend advertises ISR event-flag support.
class event_flags  // NOLINT(cppcoreguidelines-pro-type-member-init,hicpp-member-init)
{
public:
    // ---- construction / destruction ----------------------------------------

    /// @brief Constructs and initializes the event-flag group with all bits clear.
    /// @complexity O(1)
    /// @details Check valid() before relying on successful initialization.
    event_flags() noexcept = default;  // NOLINT(cppcoreguidelines-pro-type-member-init,hicpp-member-init)

    /// @brief Destroys the event-flag group if initialization succeeded.
    /// @details No concurrent operations or waiters may remain when the object
    ///          is destroyed.
    /// @warning Cleanup failure invokes the fatal hook. Call close() first to handle errors.
    ~event_flags() noexcept
    {
        if (!close().ok())
        {
            detail::fatal("microsal::event_flags destruction failed");
        }
    }

    /// @brief Releases the owned resources in thread context.
    /// @details Quiesce all users first.
    ///          On failure keep the object and its storage alive and retry only close().
    /// @return Success if closed or already empty, otherwise the backend error.
    [[nodiscard]] result close() noexcept { return detail::close_owned<osal_event_flags_destroy>(valid_, handle_); }

    /// @brief Copy construction is disabled; the backend handle has one owner.
    event_flags(const event_flags&) = delete;
    /// @brief Copy assignment is disabled; the backend handle has one owner.
    event_flags& operator=(const event_flags&) = delete;
    /// @brief Move construction is disabled; the backend handle is not transferable.
    event_flags(event_flags&&) = delete;
    /// @brief Move assignment is disabled; the backend handle is not transferable.
    event_flags& operator=(event_flags&&) = delete;

    // ---- control -----------------------------------------------------------

    /// @brief Sets one or more bits (OR operation).
    /// @param[in] bits Bitmask of bits to set.
    /// @retval microsal::ok() The bits were set successfully.
    /// @par Other errors
    /// Backend errors are returned unchanged.
    [[nodiscard]] result set(event_bits_t bits) noexcept { return osal_event_flags_set(&handle_, bits); }

    /// @brief Sets bits from ISR context.
    /// @param[in] bits Bitmask to set.
    /// @retval microsal::ok()                     Accepted; FreeRTOS defers delivery to its timer task.
    /// @retval error_code::out_of_resources   FreeRTOS could not enqueue the update.
    /// @retval error_code::not_supported      The active backend lacks ISR-safe event-flag support.
    /// @pre Keep the group alive until all deferred updates have completed.
    /// @warning Only call from an ISR when capabilities<active_backend>::has_isr_event_flags.
    /// @par Other errors
    /// Backend errors are returned unchanged.
    [[nodiscard]] result set_isr(event_bits_t bits) noexcept { return osal_event_flags_set_isr(&handle_, bits); }

    /// @brief Clears one or more bits.
    /// @param[in] bits Bitmask of bits to clear.
    /// @retval microsal::ok() The bits were cleared successfully.
    /// @par Other errors
    /// Backend errors are returned unchanged.
    [[nodiscard]] result clear(event_bits_t bits) noexcept { return osal_event_flags_clear(&handle_, bits); }

    /// @brief Returns the current bitmask as a non-blocking snapshot.
    /// @return Current bits; this is a snapshot and may immediately become stale.
    [[nodiscard]] event_bits_t get() const noexcept { return osal_event_flags_get(&handle_); }

    // ---- wait --------------------------------------------------------------

    /// @brief Waits until ANY of the specified bits are set.
    /// @param[in]  bits          Bits to wait for; at least one must be set.
    /// @param[out] actual_bits   Matched bits before clearing, or zero on failure. May be null.
    /// @param[in]  clear_on_exit Whether matched bits are cleared before return.
    /// @param[in]  timeout       Maximum wait; a negative duration waits indefinitely.
    /// @retval microsal::ok()                     At least one requested bit was set.
    /// @retval error_code::invalid_argument   The mask is zero or contains reserved bits.
    /// @retval error_code::would_block        A zero-duration poll found no match.
    /// @retval error_code::timeout            The timed wait expired.
    /// @par Other errors
    /// Backend errors are returned unchanged.
    /// @details Thread context only. Use get() for a separate group snapshot.
    /// @complexity O(1)
    /// @blocking   Potentially blocking.
    [[nodiscard]] result wait_any(event_bits_t bits, event_bits_t* actual_bits = nullptr, bool clear_on_exit = false,
                                  milliseconds timeout = milliseconds{-1}) noexcept
    {
        const tick_t ticks = (timeout.count() < 0) ? WAIT_FOREVER : clock_utils::ms_to_ticks(timeout);
        return detail::wait_event_flags(&handle_, bits, actual_bits, clear_on_exit, ticks, false);
    }

    /// @brief Waits until ALL of the specified bits are set.
    /// @param[in]  bits          Bits that must all be set.
    /// @param[out] actual_bits   Matched bits before clearing, or zero on failure. May be null.
    /// @param[in]  clear_on_exit Whether matched bits are cleared before return.
    /// @param[in]  timeout       Maximum wait; a negative duration waits indefinitely.
    /// @retval microsal::ok()                     All requested bits were set.
    /// @retval error_code::invalid_argument   The mask is zero or contains reserved bits.
    /// @retval error_code::would_block        A zero-duration poll found no match.
    /// @retval error_code::timeout            The timed wait expired.
    /// @par Other errors
    /// Backend errors are returned unchanged.
    /// @details Thread context only. Use get() for a separate group snapshot.
    [[nodiscard]] result wait_all(event_bits_t bits, event_bits_t* actual_bits = nullptr, bool clear_on_exit = false,
                                  milliseconds timeout = milliseconds{-1}) noexcept
    {
        const tick_t ticks = (timeout.count() < 0) ? WAIT_FOREVER : clock_utils::ms_to_ticks(timeout);
        return detail::wait_event_flags(&handle_, bits, actual_bits, clear_on_exit, ticks, true);
    }

    // ---- query -------------------------------------------------------------

    /// @brief Reports ownership, including partially closed resources.
    /// @return True after successful initialization until close() succeeds.
    [[nodiscard]] bool valid() const noexcept { return valid_; }

private:
    active_traits::event_flags_handle_t handle_{};
    bool                                valid_{osal_event_flags_create(&handle_).ok()};
};

/// @} // osal_event_flags

}  // namespace microsal

#endif  // MICROSAL_EVENT_FLAGS_HPP
