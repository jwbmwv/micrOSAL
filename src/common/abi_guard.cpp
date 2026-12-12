// SPDX-License-Identifier: Apache-2.0
#include <osal/osal.hpp>

namespace osal::detail
{

template<typename Backend, std::size_t TickWidth, std::size_t NativeTickWidth, unsigned DiagnosticsMode,
         bool DiagnosticsEnabled, unsigned VersionMajor, unsigned VersionMinor>
void abi_guard() noexcept
{
}

template void abi_guard<active_backend, abi_tick_width, abi_native_tick_width, abi_diagnostics_mode,
                        diagnostics_enabled, MICRO_OSAL_VERSION_MAJOR, MICRO_OSAL_VERSION_MINOR>() noexcept;

template<typename LengthType>
void message_buffer_abi_guard() noexcept
{
}

template void message_buffer_abi_guard<osal_mb_length_t>() noexcept;

}  // namespace osal::detail
