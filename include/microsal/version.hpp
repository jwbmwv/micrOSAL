// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file version.hpp
/// @brief Compile-time version information for MicrOSAL.
/// @ingroup osal_core
#pragma once

#ifndef MICROSAL_VERSION_HPP
#define MICROSAL_VERSION_HPP

#include <microutil/version.hpp>

// ---------------------------------------------------------------------------
// Version macros
// ---------------------------------------------------------------------------

/// @defgroup osal_version Version
/// @brief Compile-time version macros and query API.
/// @{

#define MICRO_OSAL_VERSION_MAJOR 1
#define MICRO_OSAL_VERSION_MINOR 0
#define MICRO_OSAL_VERSION_PATCH 0

/// @brief Encodes major.minor.patch into a single integer: (M * 10000 + m * 100 + p).
#define MICRO_OSAL_VERSION_NUMBER \
    (MICRO_OSAL_VERSION_MAJOR * 10000 + MICRO_OSAL_VERSION_MINOR * 100 + MICRO_OSAL_VERSION_PATCH)

#define MICRO_OSAL_DETAIL_STRINGIFY_IMPL(value) #value
#define MICRO_OSAL_DETAIL_STRINGIFY(value) MICRO_OSAL_DETAIL_STRINGIFY_IMPL(value)

/// @brief Version as a string literal generated from the version component macros.
#define MICRO_OSAL_VERSION_STRING                         \
    MICRO_OSAL_DETAIL_STRINGIFY(MICRO_OSAL_VERSION_MAJOR) \
    "." MICRO_OSAL_DETAIL_STRINGIFY(MICRO_OSAL_VERSION_MINOR) "." MICRO_OSAL_DETAIL_STRINGIFY(MICRO_OSAL_VERSION_PATCH)

/// @} // osal_version

namespace microsal
{

/// @brief Compile-time version descriptor.
struct version_info
{
    std::uint16_t major;  ///< Major version component.
    std::uint16_t minor;  ///< Minor version component.
    std::uint16_t patch;  ///< Patch version component.

    [[nodiscard]] constexpr std::uint32_t number() const noexcept
    {
        return microutil::version_info{major, minor, patch}.number();
    }

    /// @brief Returns the version as a dotted string literal.
    /// @return Pointer to a null-terminated string with static storage duration.
    [[nodiscard]] static constexpr const char* string() noexcept { return MICRO_OSAL_VERSION_STRING; }
};

/// @brief Returns the library version at compile-time.
/// @return The major, minor, and patch components of this library version.
/// @code
///   constexpr auto v = microsal::version();
///   static_assert(v.number() == MICRO_OSAL_VERSION_NUMBER);
/// @endcode
[[nodiscard]] constexpr version_info version() noexcept
{
    return {MICRO_OSAL_VERSION_MAJOR, MICRO_OSAL_VERSION_MINOR, MICRO_OSAL_VERSION_PATCH};
}

}  // namespace microsal

#endif  // MICROSAL_VERSION_HPP
