// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file irq_mask_guard.hpp
/// @brief Draft OSAL IRQ-mask guard API
/// @details Provides microsal::irq_mask_guard, a native-only draft abstraction for
///          very short sections that need local interrupt masking. This is not
///          a mutex, not a scheduler lock, and not an SMP-wide exclusion
///          primitive. The default implementation is out-of-line, avoiding
///          RTOS SDK headers in this public header. Define
///          @c OSAL_CFG_INLINE_IRQ_GUARD=1 to restore inline backend calls.
///          Custom bare-metal BSP hooks always dispatch inline from this header.
///          On FreeRTOS, construct this guard only from task context.
/// @ingroup osal_irq_mask_guard
#pragma once

#ifndef MICROSAL_IRQ_MASK_GUARD_HPP
#define MICROSAL_IRQ_MASK_GUARD_HPP

#include "backends.hpp"

#include <cstdint>

#ifndef OSAL_CFG_INLINE_IRQ_GUARD
#define OSAL_CFG_INLINE_IRQ_GUARD 0
#endif

#if OSAL_CFG_INLINE_IRQ_GUARD != 0 && OSAL_CFG_INLINE_IRQ_GUARD != 1
#error "OSAL_CFG_INLINE_IRQ_GUARD must be 0 or 1."
#endif

#if OSAL_CFG_INLINE_IRQ_GUARD && defined(OSAL_BACKEND_ZEPHYR)
#include <zephyr/kernel.h>
#elif OSAL_CFG_INLINE_IRQ_GUARD && defined(OSAL_BACKEND_FREERTOS)
#include "FreeRTOS.h"
#include "task.h"
#endif

#if defined(OSAL_BACKEND_BAREMETAL)
#if defined(OSAL_BM_IRQ_LOCK) && !defined(OSAL_BM_IRQ_UNLOCK)
#error "OSAL_BM_IRQ_LOCK() requires a matching OSAL_BM_IRQ_UNLOCK(state)."
#endif

#if !defined(OSAL_BM_IRQ_LOCK) && defined(OSAL_BM_IRQ_UNLOCK)
#error "OSAL_BM_IRQ_UNLOCK(state) requires a matching OSAL_BM_IRQ_LOCK()."
#endif

#if defined(OSAL_BM_IRQ_STATE_T) && !defined(OSAL_BM_IRQ_LOCK)
#error "OSAL_BM_IRQ_STATE_T requires OSAL_BM_IRQ_LOCK() and OSAL_BM_IRQ_UNLOCK(state)."
#endif
#endif

namespace microsal
{

namespace detail
{

#if OSAL_CFG_INLINE_IRQ_GUARD || (defined(OSAL_BACKEND_BAREMETAL) && defined(OSAL_BM_IRQ_LOCK))
#if defined(OSAL_BACKEND_ZEPHYR)
using irq_mask_guard_state_t = unsigned int;

[[nodiscard]] inline irq_mask_guard_state_t irq_mask_guard_lock() noexcept
{
    return irq_lock();
}

inline void irq_mask_guard_unlock(irq_mask_guard_state_t state) noexcept
{
    irq_unlock(state);
}
#elif defined(OSAL_BACKEND_FREERTOS)
using irq_mask_guard_state_t = std::uintptr_t;

[[nodiscard]] inline irq_mask_guard_state_t irq_mask_guard_lock() noexcept
{
    // taskENTER_CRITICAL() is valid only from task context; ISR context must
    // use taskENTER_CRITICAL_FROM_ISR(). Integrators may provide a portable
    // port-specific probe when their FreeRTOS port exposes one.
#if defined(OSAL_FREERTOS_IS_IN_ISR)
    configASSERT(!OSAL_FREERTOS_IS_IN_ISR());
#endif
    taskENTER_CRITICAL();
    return 0U;
}

inline void irq_mask_guard_unlock(irq_mask_guard_state_t state) noexcept
{
    (void)state;
    taskEXIT_CRITICAL();
}
#elif defined(OSAL_BACKEND_BAREMETAL)
#if defined(OSAL_BM_IRQ_STATE_T)
using irq_mask_guard_state_t = OSAL_BM_IRQ_STATE_T;
#else
using irq_mask_guard_state_t = std::uintptr_t;
#endif

#if defined(OSAL_BM_IRQ_LOCK)
[[nodiscard]] inline irq_mask_guard_state_t irq_mask_guard_lock() noexcept
{
    return OSAL_BM_IRQ_LOCK();
}

inline void irq_mask_guard_unlock(irq_mask_guard_state_t state) noexcept
{
    OSAL_BM_IRQ_UNLOCK(state);
}
#elif defined(OSAL_BM_TEST_SELF_TICK)
[[nodiscard]] inline irq_mask_guard_state_t irq_mask_guard_lock() noexcept
{
    return irq_mask_guard_state_t{};
}

inline void irq_mask_guard_unlock(irq_mask_guard_state_t state) noexcept
{
    (void)state;
}
#elif defined(__ARM_ARCH_PROFILE) && (__ARM_ARCH_PROFILE == 'M')
[[nodiscard]] inline irq_mask_guard_state_t irq_mask_guard_lock() noexcept
{
    irq_mask_guard_state_t state{};
    // Save PRIMASK and disable all interrupts in a single compiler-indivisible unit.
    __asm volatile("mrs %0, primask\n\t"
                   "cpsid i"
                   : "=r"(state)
                   :
                   : "memory");
    return state;
}

inline void irq_mask_guard_unlock(irq_mask_guard_state_t state) noexcept
{
    __asm volatile("msr primask, %0" : : "r"(state) : "memory");
}
#else
using irq_mask_guard_state_t = std::uintptr_t;

[[nodiscard]] inline irq_mask_guard_state_t irq_mask_guard_lock() noexcept
{
    return 0U;
}

inline void irq_mask_guard_unlock(irq_mask_guard_state_t state) noexcept
{
    (void)state;
}
#endif
#else
using irq_mask_guard_state_t = std::uintptr_t;

[[nodiscard]] inline irq_mask_guard_state_t irq_mask_guard_lock() noexcept
{
    return 0U;
}

inline void irq_mask_guard_unlock(irq_mask_guard_state_t state) noexcept
{
    (void)state;
}
#endif
#else
using irq_mask_guard_state_t = std::uintptr_t;

OSAL_DETAIL_C_LINKAGE_WARNING_DISABLE
extern "C"
{
    std::uintptr_t osal_irq_mask() noexcept;
    void           osal_irq_restore(std::uintptr_t state) noexcept;
}
OSAL_DETAIL_C_LINKAGE_WARNING_RESTORE

[[nodiscard]] inline irq_mask_guard_state_t irq_mask_guard_lock() noexcept
{
    return osal_irq_mask();
}

inline void irq_mask_guard_unlock(irq_mask_guard_state_t state) noexcept
{
    osal_irq_restore(state);
}
#endif

}  // namespace detail

/// @defgroup osal_irq_mask_guard OSAL IRQ Mask Guard
/// @brief Draft native-only guard for short interrupt-masked sections.
/// @{

class irq_mask_guard
{
public:
    /// @brief True when the active backend supports the draft IRQ-mask guard.
    static constexpr bool is_supported = supports_requirement<support_requirement::irq_mask_guard>;

    /// @brief Enforce IRQ-mask-guard support at compile time.
    /// @tparam Backend Backend whose IRQ-mask-guard requirement is checked.
    /// @details Compilation fails if @p Backend does not support this facility.
    template<typename Backend = active_backend>
    static consteval void require_support()
    {
        require_backend_support<support_requirement::irq_mask_guard, Backend>();
    }

    /// @brief Constructs the guard.
    /// @details Acquires the backend's IRQ-mask token on supported backends.
    ///          On FreeRTOS this maps to a task critical section.
    ///          Use only around very short sections; this is not an SMP-wide
    ///          lock. On FreeRTOS construction is task-context-only.
    irq_mask_guard() noexcept
    {
        if constexpr (is_supported)
        {
            state_ = detail::irq_mask_guard_lock();
        }
    }

    /// @brief Restores the saved interrupt-mask state on supported backends.
    /// @details Must be destroyed on the same execution context that created it.
    ~irq_mask_guard() noexcept
    {
        if constexpr (is_supported)
        {
            detail::irq_mask_guard_unlock(state_);
        }
    }

    /// @brief Copy construction is disabled; the saved mask state has one owner.
    irq_mask_guard(const irq_mask_guard&) = delete;
    /// @brief Copy assignment is disabled; the saved mask state has one owner.
    irq_mask_guard& operator=(const irq_mask_guard&) = delete;
    /// @brief Move construction is disabled to preserve lexical mask lifetime.
    irq_mask_guard(irq_mask_guard&&) = delete;
    /// @brief Move assignment is disabled to preserve lexical mask lifetime.
    irq_mask_guard& operator=(irq_mask_guard&&) = delete;

    /// @brief Returns true when the active backend supports the IRQ-mask guard.
    /// @details This is a compile-time constant; the guard always holds its
    ///          mask for its full lifetime on supported backends.
    /// @return true when the active backend supports the guard.
    [[nodiscard]] static constexpr bool active() noexcept { return is_supported; }

private:
    detail::irq_mask_guard_state_t state_{};
};

/// @} // osal_irq_mask_guard

}  // namespace microsal

#endif  // MICROSAL_IRQ_MASK_GUARD_HPP
