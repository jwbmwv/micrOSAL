// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

#pragma once

#ifndef MICROSAL_DETAIL_ABI_GUARD_HPP
#define MICROSAL_DETAIL_ABI_GUARD_HPP

#include "../diagnostics.hpp"
#include "../version.hpp"
#include <cstddef>
#include <cstdint>

namespace microsal
{

namespace detail
{

#if defined(OSAL_CFG_TICK_TYPE_U16)
inline constexpr std::size_t abi_tick_width = 16U;
#elif defined(OSAL_CFG_TICK_TYPE_U64)
inline constexpr std::size_t abi_tick_width = 64U;
#else
inline constexpr std::size_t abi_tick_width = 32U;
#endif

#if defined(OSAL_CFG_NATIVE_TICK_BITS)
inline constexpr std::size_t abi_native_tick_width = OSAL_CFG_NATIVE_TICK_BITS;
#else
inline constexpr std::size_t abi_native_tick_width = 0U;
#endif

// An undefined mode is the same configuration as an explicit 0 (off).
#if !defined(OSAL_CFG_DIAGNOSTICS) || OSAL_CFG_DIAGNOSTICS == 0
inline constexpr unsigned abi_diagnostics_mode = 0U;
#elif OSAL_CFG_DIAGNOSTICS == 1
inline constexpr unsigned abi_diagnostics_mode = 1U;
#else
inline constexpr unsigned abi_diagnostics_mode = 2U;
#endif

template<typename Backend, std::size_t TickWidth, std::size_t NativeTickWidth, unsigned DiagnosticsMode,
         bool DiagnosticsEnabled, unsigned VersionMajor>
void abi_guard() noexcept;

#if defined(__has_attribute) && !defined(__arm__) && !defined(__thumb__)
#if __has_attribute(retain)
#define OSAL_DETAIL_ABI_REFERENCE_ATTRIBUTE __attribute__((used, retain))
#endif
#endif

#if !defined(OSAL_DETAIL_ABI_REFERENCE_ATTRIBUTE) && defined(__GNUC__) && (__GNUC__ >= 11) && !defined(__arm__) && \
    !defined(__thumb__)
#define OSAL_DETAIL_ABI_REFERENCE_ATTRIBUTE __attribute__((used, retain))
#endif

/// @brief Calls an ABI guard during static initialization where `retain` is unavailable.
/// @tparam Guard  Guard instantiation required by the including translation unit.
/// @details The guard is part of the type, so differently configured translation
///          units never share a constructor symbol.
template<void (*Guard)() noexcept>
struct abi_guard_startup_reference
{
    abi_guard_startup_reference() noexcept { Guard(); }
};

// Guard references have internal linkage so every translation unit keeps its own.
// An inline variable has one COMDAT identity for all configurations, so the linker
// could keep a matching copy and discard a mismatched one.
#if defined(OSAL_DETAIL_ABI_REFERENCE_ATTRIBUTE)
static auto* const abi_guard_reference OSAL_DETAIL_ABI_REFERENCE_ATTRIBUTE =
    &abi_guard<active_backend, abi_tick_width, abi_native_tick_width, abi_diagnostics_mode, diagnostics_enabled,
               MICRO_OSAL_VERSION_MAJOR>;
#else
static const abi_guard_startup_reference<
    &abi_guard<active_backend, abi_tick_width, abi_native_tick_width, abi_diagnostics_mode, diagnostics_enabled,
               MICRO_OSAL_VERSION_MAJOR>>
    abi_guard_reference{};
#endif

}  // namespace detail

}  // namespace microsal

#endif  // MICROSAL_DETAIL_ABI_GUARD_HPP
