// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file emulated_stream_buffer.inl
/// @brief Portable emulated stream-buffer implementation.
/// @details Provides all-or-nothing writes and thresholded reads using a
///          SPSC byte ring backed by a caller-supplied static buffer,
///          with OS semaphores for blocking and ISR-safe signalling.
///
///          Design overview
///          ──────────────────────────────────────────────────────────────────
///          Internal ring (same SPSC pattern as ring_buffer.hpp, extended to
///          multi-byte operations with two-chunk std::memcpy across wrap):
///          • head_ — write index, producer-owned (std::atomic, release on
///            store).
///          • tail_ — read index,  consumer-owned (std::atomic, release on
///            store).
///          • ring_size = capacity + 1; one sentinel slot separates full/empty.
///          • No ABA issue: indices only ever increase (modulo ring_size).
///
///          Blocking semaphores (binary, max_count = 1):
///          • data_sem : given by producer after write (notifies consumer of
///            available data). Consumer takes to block when below trigger.
///          • space_sem: given by consumer after read (notifies producer of
///            freed space). Producer takes to block when ring is full.
///          Signals can coalesce: each side rechecks its predicate before waiting.
///
///          ISR safety:
///          • send_isr  : non-blocking write + osal_semaphore_give_isr(data_sem).
///          • receive_isr: non-blocking read   + osal_semaphore_give_isr(space_sem).
///          • ISR use requires has_isr_stream_buffer (including safe index atomics).
///
///          Prerequisites at the point of inclusion:
///          • <microsal/microsal.hpp> already included with the correct OSAL_BACKEND_*
///          • osal_semaphore_create/destroy/give/take/give_isr already defined
///          • osal_clock_ticks already defined
///

#pragma once

// These headers define C++ templates and must never be included inside an
// extern "C" { } block.  If this .inl file is included from within such a
// block (as all backends do), temporarily close it, pull in the headers,
// then re-open it so the function definitions that follow keep C linkage.
#ifdef __cplusplus
}  // temporarily close extern "C" (opened by the including backend)
#endif
#include <microsal/detail/atomic_compat.hpp>
#include <algorithm>
#include <cstring>
#include "emulated_byte_ring.inl"
#ifdef __cplusplus
extern "C"
{  // re-open for the function definitions below
#endif

    // ---------------------------------------------------------------------------
    // Pool sizing tuning macros
    // ---------------------------------------------------------------------------

#ifndef OSAL_EMULATED_STREAM_BUFFER_POOL_SIZE
/// @brief Maximum number of emulated stream buffers that can exist concurrently.
#define OSAL_EMULATED_STREAM_BUFFER_POOL_SIZE 8U
#endif

    namespace  // anonymous — internal to the including TU
    {

    // ---------------------------------------------------------------------------
    // Internal control object
    // ---------------------------------------------------------------------------

    struct emu_sb_obj : emu_byte_ring
    {
        std::size_t trigger;
    };

    static_assert(OSAL_EMULATED_STREAM_BUFFER_POOL_SIZE > 0U, "Stream buffer pool must not be empty.");
    static emu_sb_obj                 emu_sb_pool[OSAL_EMULATED_STREAM_BUFFER_POOL_SIZE]{};
    static emu_slot_pool<emu_sb_pool> emu_sb_slots;

    }  // anonymous namespace

    // ---------------------------------------------------------------------------
    // C-linkage stream buffer functions
    // ---------------------------------------------------------------------------

    // Uses a lock-free SPSC byte ring with binary semaphores for blocking
    // I/O and ISR-safe signalling.  The caller must supply capacity + 1
    // bytes of storage to accommodate the ring sentinel slot.
    microsal::result osal_stream_buffer_create(microsal::active_traits::stream_buffer_handle_t* handle, void* buffer,
                                               std::size_t capacity, std::size_t trigger_level) noexcept
    {
        if (!handle || !buffer || capacity == 0U || capacity == SIZE_MAX || trigger_level > capacity) [[unlikely]]
        {
            return microsal::error_code::invalid_argument;
        }

        emu_sb_obj* s = emu_sb_slots.acquire();
        if (!s)
        {
            return microsal::error_code::out_of_resources;
        }

        if (const auto status = s->initialize(buffer, capacity); !status.ok())
        {
            emu_sb_slots.release(s);
            return status;
        }
        s->trigger     = trigger_level == 0U ? 1U : trigger_level;
        handle->native = s;
        return microsal::ok();
    }

    microsal::result osal_stream_buffer_destroy(microsal::active_traits::stream_buffer_handle_t* handle) noexcept
    {
        if (!handle || !handle->native) [[unlikely]]
        {
            return microsal::error_code::not_initialized;
        }
        auto* s = static_cast<emu_sb_obj*>(handle->native);
        if (const auto status = s->close(); !status.ok())
        {
            return status;
        }
        emu_sb_slots.release(s);
        handle->native = nullptr;
        return microsal::ok();
    }

    // ---------------------------------------------------------------------------
    // Send (producer)
    // ---------------------------------------------------------------------------

    microsal::result osal_stream_buffer_send(microsal::active_traits::stream_buffer_handle_t* handle, const void* data,
                                             std::size_t len, microsal::tick_t timeout_ticks) noexcept
    {
        if (!handle || !handle->native) [[unlikely]]
        {
            return microsal::error_code::not_initialized;
        }
        if (!data || len == 0U) [[unlikely]]
        {
            return microsal::error_code::invalid_argument;
        }
        auto* s = static_cast<emu_sb_obj*>(handle->native);
        if (len > s->capacity())
        {
            return microsal::error_code::invalid_argument;
        }

        const emu_deadline deadline{timeout_ticks};

        while (true)
        {
            if (s->free_space() >= len)
            {
                s->write(static_cast<const std::uint8_t*>(data), len);
                microsal::detail::check_buffer_wake(
                    osal_semaphore_give(&s->data_sem));  // wake consumer; idempotent if binary
                return microsal::ok();
            }

            const auto remaining = deadline.remaining();
            if (remaining == microsal::NO_WAIT)
            {
                return microsal::error_code::timeout;
            }

            if (const auto waited = osal_semaphore_take(&s->space_sem, remaining); !waited.ok())
            {
                return waited;
            }
        }
    }

    microsal::result osal_stream_buffer_send_isr(microsal::active_traits::stream_buffer_handle_t* handle,
                                                 const void* data, std::size_t len) noexcept
    {
        if (!handle || !handle->native) [[unlikely]]
        {
            return microsal::error_code::not_initialized;
        }
        if (!data || len == 0U) [[unlikely]]
        {
            return microsal::error_code::invalid_argument;
        }
        auto* s = static_cast<emu_sb_obj*>(handle->native);
        if (len > s->capacity())
        {
            return microsal::error_code::invalid_argument;
        }
        if (s->free_space() < len)
        {
            return microsal::error_code::timeout;
        }

        s->write(static_cast<const std::uint8_t*>(data), len);
        microsal::detail::check_buffer_wake(osal_semaphore_give_isr(&s->data_sem));
        return microsal::ok();
    }

    // ---------------------------------------------------------------------------
    // Receive (consumer)
    // ---------------------------------------------------------------------------

    std::size_t osal_stream_buffer_receive(microsal::active_traits::stream_buffer_handle_t* handle, void* buf,
                                           std::size_t max_len, microsal::tick_t timeout_ticks) noexcept
    {
        if (!handle || !handle->native || !buf || max_len == 0U) [[unlikely]]
        {
            return 0U;
        }
        auto* s = static_cast<emu_sb_obj*>(handle->native);

        const emu_deadline deadline{timeout_ticks};

        while (true)
        {
            const std::size_t avail = s->available();
            if (avail >= s->trigger)
            {
                const std::size_t n = std::min(avail, max_len);
                s->read(static_cast<std::uint8_t*>(buf), n);
                microsal::detail::check_buffer_wake(
                    osal_semaphore_give(&s->space_sem));  // wake producer; idempotent if binary
                return n;
            }

            const auto remaining = deadline.remaining();
            if (remaining == microsal::NO_WAIT)
            {
                return 0U;
            }

            if (const auto waited = osal_semaphore_take(&s->data_sem, remaining); !waited.ok())
            {
                return 0U;
            }
        }
    }

    std::size_t osal_stream_buffer_receive_isr(microsal::active_traits::stream_buffer_handle_t* handle, void* buf,
                                               std::size_t max_len) noexcept
    {
        if (!handle || !handle->native || !buf || max_len == 0U) [[unlikely]]
        {
            return 0U;
        }
        auto* s = static_cast<emu_sb_obj*>(handle->native);

        const std::size_t avail = s->available();
        if (avail < s->trigger)
        {
            return 0U;
        }

        const std::size_t n = std::min(avail, max_len);
        s->read(static_cast<std::uint8_t*>(buf), n);
        microsal::detail::check_buffer_wake(osal_semaphore_give_isr(&s->space_sem));
        return n;
    }

    // ---------------------------------------------------------------------------
    // Query
    // ---------------------------------------------------------------------------

    std::size_t osal_stream_buffer_available(const microsal::active_traits::stream_buffer_handle_t* handle) noexcept
    {
        if (!handle || !handle->native) [[unlikely]]
        {
            return 0U;
        }
        return static_cast<const emu_sb_obj*>(handle->native)->available();
    }

    std::size_t osal_stream_buffer_free_space(const microsal::active_traits::stream_buffer_handle_t* handle) noexcept
    {
        if (!handle || !handle->native) [[unlikely]]
        {
            return 0U;
        }
        return static_cast<const emu_sb_obj*>(handle->native)->free_space();
    }

    // ---------------------------------------------------------------------------
    // Reset
    // ---------------------------------------------------------------------------

    microsal::result osal_stream_buffer_reset(microsal::active_traits::stream_buffer_handle_t* handle) noexcept
    {
        if (!handle || !handle->native) [[unlikely]]
        {
            return microsal::error_code::not_initialized;
        }
        auto* s = static_cast<emu_sb_obj*>(handle->native);
        // Flush by advancing tail to head — consumer discards all pending data.
        s->tail.store(s->head.load(std::memory_order_acquire), std::memory_order_release);
        return microsal::ok();
    }
