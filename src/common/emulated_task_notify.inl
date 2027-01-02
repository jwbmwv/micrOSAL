// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file emulated_task_notify.inl
/// @brief Task-notification stub for backends without a native notify primitive.
/// @details All three task-notification functions return
///          @c error_code::not_supported.  The @c if @c constexpr guard in
///          @c microsal::thread ensures none of these are called when
///          @c has_task_notification == false; the stubs exist solely to
///          satisfy the linker in case the guard is bypassed.
///
///          #include inside the `extern "C"` block of any backend .cpp where
///          capabilities<backend>::has_task_notification == false.
///

#pragma once

// ---------------------------------------------------------------------------
// Task notification (stub — not natively supported on this backend)
// ---------------------------------------------------------------------------

microsal::result osal_task_notify(microsal::active_traits::thread_handle_t* handle, std::uint32_t value) noexcept
{
    (void)handle;
    (void)value;
    return microsal::error_code::not_supported;
}

microsal::result osal_task_notify_isr(microsal::active_traits::thread_handle_t* handle, std::uint32_t value) noexcept
{
    (void)handle;
    (void)value;
    return microsal::error_code::not_supported;
}

microsal::result osal_task_notify_wait(std::uint32_t clear_on_entry, std::uint32_t clear_on_exit,
                                       std::uint32_t* value_out, microsal::tick_t timeout_ticks) noexcept
{
    (void)clear_on_entry;
    (void)clear_on_exit;
    (void)value_out;
    (void)timeout_ticks;
    return microsal::error_code::not_supported;
}
