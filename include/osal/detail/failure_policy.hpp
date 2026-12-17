// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "../error.hpp"

#include <cstdlib>

#if defined(OSAL_CFG_WARN_UNCHECKED) && OSAL_CFG_WARN_UNCHECKED
#define OSAL_DETAIL_UNCHECKED_DEPRECATED(message) [[deprecated(message)]]
#else
#define OSAL_DETAIL_UNCHECKED_DEPRECATED(message)
#endif

namespace osal::detail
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

}  // namespace osal::detail
