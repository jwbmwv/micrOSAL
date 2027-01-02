// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

#pragma once

#ifndef MICROSAL_DETAIL_FAILURE_POLICY_HPP
#define MICROSAL_DETAIL_FAILURE_POLICY_HPP

#include "../error.hpp"

#include <cstdlib>

#if defined(OSAL_CFG_WARN_UNCHECKED) && OSAL_CFG_WARN_UNCHECKED
#define OSAL_DETAIL_UNCHECKED_DEPRECATED(message) [[deprecated(message)]]
#else
#define OSAL_DETAIL_UNCHECKED_DEPRECATED(message)
#endif

namespace microsal::detail
{

/// @brief Handles an error discarded by an unchecked void API.
/// @param[in] operation Name of the operation that failed.
/// @param[in] code      Error returned by the backend.
/// @details Integrators may provide a strong definition to replace the weak
///          default. The hook must be safe in the calling context, including ISR.
extern "C" void osal_on_unchecked_failure(const char* operation, error_code code) noexcept;

/// @brief Handles an unrecoverable OSAL lifetime or state failure.
/// @param[in] reason Description of the failure.
/// @details Integrators may provide a strong definition to replace the weak
///          default. If the hook returns, the caller still aborts.
extern "C" void osal_on_fatal(const char* reason) noexcept;

inline void report_unchecked_failure(const char* operation, result status) noexcept
{
    if (!status.ok())
    {
        osal_on_unchecked_failure(operation, status.code());
    }
}

[[noreturn]] inline void fatal(const char* reason) noexcept
{
    osal_on_fatal(reason);
    std::abort();
}

/// @brief Transfer control to platform recovery after an internal synchronization failure.
/// @param[in] operation Failed operation. The affected subsystem must be isolated before restart.
/// @param[in] code      Backend status that prevented safe continuation.
/// @details A platform override must not return. Returning invokes the fatal policy.
extern "C" void osal_on_sync_failure(const char* operation, error_code code) noexcept;

[[noreturn]] void sync_failure(const char* operation, error_code code) noexcept;

// A partially destroyed composite still owns its remaining children.
template<auto Destroy, typename Handle>
[[nodiscard]] inline result close_owned(bool& owned, Handle& handle) noexcept
{
    if (!owned)
    {
        return ok();
    }
    const auto status = Destroy(&handle);
    if (status.ok())
    {
        owned = false;
    }
    return status;
}

inline void require_release(const char* operation, result status) noexcept
{
    if (!status.ok())
    {
        sync_failure(operation, status.code());
    }
}

inline void require_ownership(result status) noexcept
{
    require_release("internal mutex release", status);
}

// Only for mandatory blocking acquisitions and idempotent broadcasts.
// Never replay an unlock or repeat an acquisition that returned owner_died.
template<typename Operation>
inline void require_sync(const char* name, Operation operation) noexcept
{
    auto status = operation();
    if (status == error_code::timeout || status == error_code::would_block || status == error_code::out_of_resources)
    {
        status = operation();
    }
    if (!status.ok())
    {
        sync_failure(name, status.code());
    }
}

// Binary buffer notifications coalesce. The data transfer already committed.
inline void check_buffer_wake(result status) noexcept
{
    if (status != error_code::overflow)
    {
        report_unchecked_failure("buffer wake", status);
    }
}

}  // namespace microsal::detail

#endif  // MICROSAL_DETAIL_FAILURE_POLICY_HPP
