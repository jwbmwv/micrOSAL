// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file barrier.hpp
/// @brief OSAL thread barrier — rendezvous / synchronisation point
/// @details Provides microsal::barrier, which blocks a configurable number of threads
///          until all of them have called wait().  On the final (N-th) call,
///          all blocked threads are released simultaneously.
///
///          The last (N-th) arriving thread receives
///          error_code::barrier_serial (mirroring POSIX PTHREAD_BARRIER_SERIAL_THREAD)
///          so it can act as the "serial" thread responsible for resetting shared
///          state; all other threads receive result::ok().
///
///          Availability:
///          - Natively supported on POSIX, Linux, NuttX, QNX, RTEMS, and
///            INTEGRITY (pthread_barrier_t).
///          - All other current backends use the shared emulated barrier built
///            from microsal::mutex + microsal::condvar.
///
/// @ingroup osal_barrier
#pragma once

#ifndef MICROSAL_BARRIER_HPP
#define MICROSAL_BARRIER_HPP

#include "backends.hpp"
#include "detail/failure_policy.hpp"
#include "error.hpp"
#include "types.hpp"
#include <cstdint>

OSAL_DETAIL_C_LINKAGE_WARNING_DISABLE
extern "C"
{
    /// @brief Create a barrier for a fixed number of participants.
    /// @param[out] handle Handle storage to initialise.
    /// @param[in]  count  Required number of participants; must be nonzero.
    /// @return The backend result; consult its error code if creation fails.
    microsal::result osal_barrier_create(microsal::active_traits::barrier_handle_t* handle, unsigned count) noexcept;

    /// @brief Destroy a previously created barrier.
    /// @param[in,out] handle Handle to destroy.
    /// @return The backend result; consult its error code if destruction fails.
    microsal::result osal_barrier_destroy(microsal::active_traits::barrier_handle_t* handle) noexcept;

    /// @brief Blocks until @a count threads have called osal_barrier_wait().
    /// @param[in,out] handle Initialised barrier handle.
    /// @retval microsal::ok()                       Returned to the first N-1 threads.
    /// @retval microsal::error_code::barrier_serial Returned to the final serial thread, conventionally
    ///                                          responsible for resetting shared state before others proceed.
    microsal::result osal_barrier_wait(microsal::active_traits::barrier_handle_t* handle) noexcept;
}  // extern "C"
OSAL_DETAIL_C_LINKAGE_WARNING_RESTORE

namespace microsal
{

/// @defgroup osal_barrier OSAL Barrier
/// @brief Thread rendezvous / synchronisation point.
/// @{

/// @brief OSAL thread barrier.
/// @details Blocks each calling thread until exactly @a count threads have
///          called wait().  The last (N-th) thread to arrive receives a
///          barrier_serial result; all others receive ok().
///
/// @note  Non-copyable, non-movable; no dynamic allocation; OS handle stored inline.
class barrier
{
public:
    // ---- construction / destruction ----------------------------------------

    /// @brief Constructs and initialises the barrier.
    /// @param[in] count Number of threads that must call wait() before any
    ///                  are released.  Must be >= 1.
    /// @details The barrier must outlive all participating calls to wait().
    ///          Initialization failure is reported by valid(); wait() on an
    ///          unsupported backend returns not_supported.
    /// @complexity O(1)
    /// @blocking   Never.
    explicit barrier(unsigned count) noexcept
    {
        if constexpr (active_capabilities::has_barrier)
        {
            valid_ = osal_barrier_create(&handle_, count).ok();
        }
    }

    /// @brief Destroys the barrier if initialization succeeded.
    /// @details All participating threads must have stopped using the barrier
    ///          before its lifetime ends.
    /// @warning Cleanup failure invokes the fatal hook. Call close() first to handle errors.
    ~barrier() noexcept
    {
        if (!close().ok())
        {
            detail::fatal("microsal::barrier destruction failed");
        }
    }

    /// @brief Releases the owned resources in thread context.
    /// @details Quiesce all users first.
    ///          On failure keep the object and its storage alive and retry only close().
    /// @return Success if closed or already empty, otherwise the backend error.
    [[nodiscard]] result close() noexcept
    {
        if constexpr (active_capabilities::has_barrier)
        {
            return detail::close_owned<osal_barrier_destroy>(valid_, handle_);
        }
        return ok();
    }

    /// @brief Copy construction is disabled; the barrier handle has one owner.
    barrier(const barrier&) = delete;
    /// @brief Copy assignment is disabled; the barrier handle has one owner.
    barrier& operator=(const barrier&) = delete;
    /// @brief Move construction is disabled; the barrier handle is not transferable.
    barrier(barrier&&) = delete;
    /// @brief Move assignment is disabled; the barrier handle is not transferable.
    barrier& operator=(barrier&&) = delete;

    // ---- operations --------------------------------------------------------

    /// @brief Waits until all @a count threads have arrived at this barrier.
    /// @details Requires a successfully initialized barrier. This is a
    ///          thread-context blocking operation; it has no timeout.
    /// @retval microsal::ok()                       Returned to the first N-1 threads.
    /// @retval microsal::error_code::barrier_serial Returned to the final serial thread, conventionally
    ///                                          responsible for resetting shared state before others proceed.
    /// @complexity O(1)
    /// @blocking   Until all participants arrive.
    [[nodiscard]] result wait() noexcept
    {
        if constexpr (active_capabilities::has_barrier)
        {
            return osal_barrier_wait(&handle_);
        }
        return error_code::not_supported;
    }

    // ---- query -------------------------------------------------------------

    /// @brief Reports ownership, including partially closed resources.
    /// @return True after successful initialization until close() succeeds.
    [[nodiscard]] bool valid() const noexcept { return valid_; }

private:
    bool                            valid_{false};
    active_traits::barrier_handle_t handle_{};
};

/// @} // osal_barrier

}  // namespace microsal

#endif  // MICROSAL_BARRIER_HPP
