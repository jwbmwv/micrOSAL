// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file emulated_spinlock.inl
/// @brief Spinlock stub for backends that do not provide a native spinlock.
/// @details All five spinlock functions return @c error_code::not_supported
///          (create, lock, try_lock) or a no-op (destroy, unlock).
///          The @c if @c constexpr guard in @c microsal::spinlock ensures none of
///          these are called when @c has_spinlock == false; the stubs exist
///          solely to satisfy the linker in case the guard is bypassed.
///
///          #include inside the `extern "C"` block of any backend .cpp where
///          capabilities<backend>::has_spinlock == false.
///

#pragma once

// ---------------------------------------------------------------------------
// Spinlock (stub — not natively supported on this backend)
// ---------------------------------------------------------------------------

microsal::result osal_spinlock_create(microsal::active_traits::spinlock_handle_t* handle) noexcept
{
    if (handle)
    {
        handle->native = nullptr;
    }
    return microsal::error_code::not_supported;
}

microsal::result osal_spinlock_destroy(microsal::active_traits::spinlock_handle_t* handle) noexcept
{
    (void)handle;
    return microsal::ok();
}

microsal::result osal_spinlock_lock(microsal::active_traits::spinlock_handle_t* handle) noexcept
{
    (void)handle;
    return microsal::error_code::not_supported;
}

bool osal_spinlock_try_lock(microsal::active_traits::spinlock_handle_t* handle) noexcept
{
    (void)handle;
    return false;
}

void osal_spinlock_unlock(microsal::active_traits::spinlock_handle_t* handle) noexcept
{
    (void)handle;
}
