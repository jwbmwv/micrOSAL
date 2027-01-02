// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file spinlock.hpp
/// @brief OSAL spinlock — low-level spin-wait primitive
/// @details Provides microsal::spinlock, a busy-wait lock intended for very short
///          critical sections on SMP systems (e.g. protecting a shared
///          variable whose access takes < 10 cycles). On Zephyr SMP,
///          try_lock() may also spin while another CPU holds the lock.
///
///          Availability:
///          - Native spinlock: capabilities<active_backend>::has_spinlock == true
///            (currently Zephyr, via k_spinlock, and FreeRTOS SMP builds).
///          - On all other backends lock() returns error_code::not_supported;
///            use a mutex instead. For a hard compile-time requirement, call
///            microsal::spinlock::require_support().
///
///          @warning Holding a spinlock for long durations starves other CPUs.
///                   Use only to protect the minimum possible number of
///                   instructions.
///
/// @ingroup osal_spinlock
#pragma once

#ifndef MICROSAL_SPINLOCK_HPP
#define MICROSAL_SPINLOCK_HPP

#include "backends.hpp"
#include "error.hpp"
#include "types.hpp"
#include <cstdint>

OSAL_DETAIL_C_LINKAGE_WARNING_DISABLE
extern "C"
{
    /// @brief Create a native spinlock.
    /// @param[out] handle Handle storage to initialise.
    /// @return The backend result; consult its error code if creation fails.
    microsal::result osal_spinlock_create(microsal::active_traits::spinlock_handle_t* handle) noexcept;
    /// @brief Destroy a native spinlock.
    /// @param[in,out] handle Handle to destroy.
    /// @return The backend result; consult its error code if destruction fails.
    microsal::result osal_spinlock_destroy(microsal::active_traits::spinlock_handle_t* handle) noexcept;
    /// @brief Acquire a native spinlock, spinning until available.
    /// @param[in,out] handle Initialised spinlock handle.
    /// @return The backend result; consult its error code if acquisition fails.
    microsal::result osal_spinlock_lock(microsal::active_traits::spinlock_handle_t* handle) noexcept;
    /// @brief Attempt to acquire a native spinlock.
    /// @param[in,out] handle Initialised spinlock handle.
    /// @return true if acquired, false otherwise; on Zephyr SMP this may spin
    ///         until another CPU releases the lock.
    bool osal_spinlock_try_lock(microsal::active_traits::spinlock_handle_t* handle) noexcept;
    /// @brief Release a native spinlock.
    /// @param[in,out] handle Initialised spinlock handle held by the caller.
    void osal_spinlock_unlock(microsal::active_traits::spinlock_handle_t* handle) noexcept;
}  // extern "C"
OSAL_DETAIL_C_LINKAGE_WARNING_RESTORE

namespace microsal
{

/// @defgroup osal_spinlock OSAL Spinlock
/// @brief Low-level spin-wait lock for very short SMP critical sections.
/// @{

/// @brief OSAL spinlock.
/// @details On backends supporting native spinlocks (has_spinlock == true) this
///          maps directly to the backend primitive.  On all other backends,
///          lock() / try_lock() return error_code::not_supported so that
///          callers can use @c if constexpr to provide an alternative path.
///          For code that must not build without a native spinlock, use
///          require_support().
///
/// @note  No dynamic allocation.  The OS handle is stored inline.
/// @note  Non-copyable and non-movable.
class spinlock
{
public:
    /// @brief True when the active backend provides a native spinlock.
    static constexpr bool is_supported = supports_requirement<support_requirement::spinlock>;

    /// @brief Enforce native spinlock support at compile time.
    /// @tparam Backend Backend whose spinlock requirement is checked.
    /// @details Compilation fails if @p Backend does not support spinlocks.
    template<typename Backend = active_backend>
    static consteval void require_support()
    {
        require_backend_support<support_requirement::spinlock, Backend>();
    }

    // ---- construction / destruction ----------------------------------------

    /// @brief Constructs and initializes the spinlock when supported.
    /// @details Check valid() to determine whether initialization succeeded.
    /// @complexity O(1)
    /// @blocking   Never.
    spinlock() noexcept
    {
        if constexpr (active_capabilities::has_spinlock)
        {
            valid_ = osal_spinlock_create(&handle_).ok();
        }
    }

    /// @brief Destroys the initialized spinlock.
    /// @details The lock must not be held and no thread may still use it.
    ~spinlock() noexcept
    {
        if constexpr (active_capabilities::has_spinlock)
        {
            if (valid_)
            {
                (void)osal_spinlock_destroy(&handle_);
                valid_ = false;
            }
        }
    }

    /// @brief Copy construction is disabled; the native lock has one owner.
    spinlock(const spinlock&) = delete;
    /// @brief Copy assignment is disabled; the native lock has one owner.
    spinlock& operator=(const spinlock&) = delete;
    /// @brief Move construction is disabled; the native lock is not transferable.
    spinlock(spinlock&&) = delete;
    /// @brief Move assignment is disabled; the native lock is not transferable.
    spinlock& operator=(spinlock&&) = delete;

    // ---- operations --------------------------------------------------------

    /// @brief Acquires the spinlock, busy-waiting until it is free.
    /// @return Success or not_supported when the active backend has no spinlock;
    ///         other backend errors may also be returned.
    /// @details Only for very short thread-context critical sections. Do not
    ///          use from ISR context; check backend rules before use.
    /// @retval microsal::ok()                The spinlock was acquired.
    /// @retval error_code::not_supported The backend does not provide a native spinlock.
    /// @warning Do NOT call from interrupt context on all backends.
    /// @complexity O(1) amortised (busy-waits until acquired).
    /// @blocking   Spins until acquired.
    [[nodiscard]] result lock() noexcept
    {
        if constexpr (active_capabilities::has_spinlock)
        {
            return osal_spinlock_lock(&handle_);
        }
        else
        {
            return error_code::not_supported;
        }
    }

    /// @brief Attempts to acquire the spinlock.
    /// @return true if acquired; false if unavailable or backend unsupported.
    /// @details Thread-context operation. On Zephyr SMP, this may spin until
    ///          another CPU releases the lock.
    /// @complexity O(1) except on Zephyr SMP, where contention may cause spinning.
    /// @blocking   May spin on Zephyr SMP while another CPU holds the lock.
    [[nodiscard]] bool try_lock() noexcept
    {
        if constexpr (active_capabilities::has_spinlock)
        {
            return osal_spinlock_try_lock(&handle_);
        }
        else
        {
            return false;
        }
    }

    /// @brief Releases the spinlock.
    /// @details The caller must own the lock. Thread context only.
    /// @complexity O(1)
    /// @blocking   Never.
    void unlock() noexcept
    {
        if constexpr (active_capabilities::has_spinlock)
        {
            osal_spinlock_unlock(&handle_);
        }
    }

    // ---- RAII guard --------------------------------------------------------

    /// @brief RAII lock guard for spinlock.
    /// @details Attempts acquisition on construction and calls unlock() on
    ///          destruction; acquisition errors are not exposed by this guard.
    class lock_guard
    {
    public:
        /// @brief Constructs the guard and attempts to acquire the spinlock.
        /// @param[in,out] sl Lock to acquire and release.
        /// @details The lock must outlive the guard. Acquisition errors are not
        ///          exposed by this guard; destruction always calls unlock().
        explicit lock_guard(spinlock& sl) noexcept : sl_(sl) { (void)sl_.lock(); }
        /// @brief Attempts to release the spinlock.
        ~lock_guard() noexcept { sl_.unlock(); }

        /// @brief Copy construction is disabled to prevent duplicate unlocks.
        lock_guard(const lock_guard&) = delete;
        /// @brief Copy assignment is disabled to prevent duplicate unlocks.
        lock_guard& operator=(const lock_guard&) = delete;
        /// @brief Move construction is disabled to preserve guard ownership.
        lock_guard(lock_guard&&) = delete;
        /// @brief Move assignment is disabled to preserve guard ownership.
        lock_guard& operator=(lock_guard&&) = delete;

    private:
        spinlock& sl_;
    };

    // ---- query -------------------------------------------------------------

    /// @brief Returns true if the spinlock was successfully initialised.
    /// @return true if the active backend provided and initialized the spinlock.
    [[nodiscard]] bool valid() const noexcept { return valid_; }

private:
    bool                             valid_{false};
    active_traits::spinlock_handle_t handle_{};
};

/// @} // osal_spinlock

}  // namespace microsal

#endif  // MICROSAL_SPINLOCK_HPP
