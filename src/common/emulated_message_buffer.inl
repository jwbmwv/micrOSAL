// SPDX-License-Identifier: Apache-2.0
/// @file emulated_message_buffer.inl
/// @brief Portable emulated message-buffer implementation.
/// @details Provides FreeRTOS-compatible message-buffer semantics on top of
///          the same SPSC lock-free ring as the stream-buffer, with each
///          message framed using the configured length type and native byte order.
///
///          Protocol on the wire
///          ──────────────────────────────────────────────────────────────────
///          [ osal_mb_length_t length ][ payload bytes ... ]
///
///          Atomicity guarantee (SPSC)
///          ──────────────────────────────────────────────────────────────────
///          The producer writes the full frame (header + payload) before
///          storing the updated head_ index, so the consumer never observes a
///          visible partial frame. It first checks available >=
///          sizeof(header) + header.length before consuming a message.
///
///          Blocking semaphores (binary, max_count = 1):
///          • data_sem : given per complete message sent.  Binary is sufficient
///            because the consumer drains ALL complete messages in a tight loop
///            before blocking again.
///          • space_sem: given per complete message received.  Binary is
///            sufficient for the same reason.
///
///          Note on naming: this file uses the prefix "emu_mb_" for its ring
///          helpers and pool objects so that both this file and
///          emulated_stream_buffer.inl can be included into the same
///          translation unit without name collisions in the anonymous
///          namespace.
///
///          Prerequisites at the point of inclusion:
///          • <osal/osal.hpp> already included with the correct OSAL_BACKEND_*
///          • osal_semaphore_create/destroy/give/take/give_isr already defined
///          • osal_clock_ticks already defined
///
/// @copyright Copyright (c) 2026 James Baldwin. AI-assisted — see NOTICE.

#pragma once

// These headers define C++ templates and must never be included inside an
// extern "C" { } block.  If this .inl file is included from within such a
// block (as all backends do), temporarily close it, pull in the headers,
// then re-open it so the function definitions that follow keep C linkage.
#ifdef __cplusplus
}  // temporarily close extern "C" (opened by the including backend)
#endif
#include <osal/detail/atomic_compat.hpp>
#include <algorithm>
#include <cstring>
#include <limits>
#include "emulated_byte_ring.inl"
#ifdef __cplusplus
extern "C"
{  // re-open for the function definitions below
#endif

    // ---------------------------------------------------------------------------
    // Pool sizing tuning macro
    // ---------------------------------------------------------------------------

#ifndef OSAL_EMULATED_MESSAGE_BUFFER_POOL_SIZE
/// @brief Maximum number of emulated message buffers that can exist concurrently.
#define OSAL_EMULATED_MESSAGE_BUFFER_POOL_SIZE 8U
#endif

    // osal_mb_length_t and kMsgHeaderBytes are defined in message_buffer.hpp,
    // which is included before this .inl via osal.hpp.

    namespace  // anonymous — internal to the including TU
    {

    // ---------------------------------------------------------------------------
    // Internal control object
    // ---------------------------------------------------------------------------

    using emu_mb_obj = emu_byte_ring;

    static emu_mb_obj                 emu_mb_pool[OSAL_EMULATED_MESSAGE_BUFFER_POOL_SIZE]{};
    static emu_slot_pool<emu_mb_pool> emu_mb_slots;

    static bool emu_mb_valid_length(std::size_t len) noexcept
    {
        // Validate both the stored prefix and the complete frame before adding.
        return len != 0U && len <= (std::numeric_limits<osal_mb_length_t>::max)() && len <= SIZE_MAX - kMsgHeaderBytes;
    }

    static void emu_mb_write_frame(emu_mb_obj* s, const void* msg, std::size_t len) noexcept
    {
        const auto header = static_cast<osal_mb_length_t>(len);
        const auto head   = s->head.load(std::memory_order_relaxed);
        const auto next   = s->copy_in(head, reinterpret_cast<const std::uint8_t*>(&header), kMsgHeaderBytes);
        // Publish header and payload together.
        s->head.store(s->copy_in(next, static_cast<const std::uint8_t*>(msg), len), std::memory_order_release);
    }

    }  // anonymous namespace

    // ---------------------------------------------------------------------------
    // C-linkage message buffer functions
    // ---------------------------------------------------------------------------

    // Uses the same lock-free SPSC ring as the stream buffer, but frames
    // each message as a native length prefix followed by the payload.
    // The caller must supply capacity + 1 bytes of storage.
    osal::result osal_message_buffer_create(osal::active_traits::message_buffer_handle_t* handle, void* buffer,
                                            std::size_t capacity) noexcept
    {
        if (!handle || !buffer || capacity == SIZE_MAX || capacity <= kMsgHeaderBytes) [[unlikely]]
        {
            return osal::error_code::invalid_argument;
        }

        emu_mb_obj* s = emu_mb_slots.acquire();
        if (!s)
        {
            return osal::error_code::out_of_resources;
        }

        if (const auto status = s->initialize(buffer, capacity); !status.ok())
        {
            emu_mb_slots.release(s);
            return osal::error_code::out_of_resources;
        }
        handle->native = s;
        return osal::ok();
    }

    osal::result osal_message_buffer_destroy(osal::active_traits::message_buffer_handle_t* handle) noexcept
    {
        if (!handle || !handle->native) [[unlikely]]
        {
            return osal::error_code::not_initialized;
        }
        auto* s = static_cast<emu_mb_obj*>(handle->native);
        if (const auto status = s->close(); !status.ok())
        {
            return status;
        }
        emu_mb_slots.release(s);
        handle->native = nullptr;
        return osal::ok();
    }

    // ---------------------------------------------------------------------------
    // Send (producer)
    // ---------------------------------------------------------------------------

    // Writes a native length header followed by len payload bytes as a
    // single atomic frame.  The consumer will never see a partial message.
    osal::result osal_message_buffer_send(osal::active_traits::message_buffer_handle_t* handle, const void* msg,
                                          std::size_t len, osal::tick_t timeout_ticks) noexcept
    {
        if (!handle || !handle->native) [[unlikely]]
        {
            return osal::error_code::not_initialized;
        }
        if (!msg || !emu_mb_valid_length(len)) [[unlikely]]
        {
            return osal::error_code::invalid_argument;
        }
        auto* s = static_cast<emu_mb_obj*>(handle->native);

        const std::size_t frame_size = kMsgHeaderBytes + len;
        if (frame_size > s->capacity()) [[unlikely]]
        {
            return osal::error_code::invalid_argument;
        }

        const emu_deadline deadline{timeout_ticks};

        while (true)
        {
            if (s->free_space() >= frame_size)
            {
                emu_mb_write_frame(s, msg, len);
                osal::detail::check_buffer_wake(osal_semaphore_give(&s->data_sem));  // notify consumer
                return osal::ok();
            }

            const auto remaining = deadline.remaining();
            if (remaining == osal::NO_WAIT)
            {
                return osal::error_code::timeout;
            }

            if (const auto waited = osal_semaphore_take(&s->space_sem, remaining); !waited.ok())
            {
                return waited;
            }
        }
    }

    osal::result osal_message_buffer_send_isr(osal::active_traits::message_buffer_handle_t* handle, const void* msg,
                                              std::size_t len) noexcept
    {
        if (!handle || !handle->native) [[unlikely]]
        {
            return osal::error_code::not_initialized;
        }
        if (!msg || !emu_mb_valid_length(len)) [[unlikely]]
        {
            return osal::error_code::invalid_argument;
        }
        auto*             s          = static_cast<emu_mb_obj*>(handle->native);
        const std::size_t frame_size = kMsgHeaderBytes + len;
        if (s->free_space() < frame_size)
        {
            return osal::error_code::timeout;
        }

        emu_mb_write_frame(s, msg, len);
        osal::detail::check_buffer_wake(osal_semaphore_give_isr(&s->data_sem));
        return osal::ok();
    }

    // ---------------------------------------------------------------------------
    // Receive (consumer)
    // ---------------------------------------------------------------------------

    // Reads the native length header, then copies at most max_len bytes of
    // payload into buf (excess payload is discarded).
    std::size_t osal_message_buffer_receive(osal::active_traits::message_buffer_handle_t* handle, void* buf,
                                            std::size_t max_len, osal::tick_t timeout_ticks) noexcept
    {
        if (!handle || !handle->native || !buf || max_len == 0U) [[unlikely]]
        {
            return 0U;
        }
        auto* s = static_cast<emu_mb_obj*>(handle->native);

        const emu_deadline deadline{timeout_ticks};

        while (true)
        {
            const std::size_t avail = s->available();
            if (avail >= kMsgHeaderBytes)
            {
                // Peek at the length header without advancing the read index.
                osal_mb_length_t msg_len = 0U;
                s->peek(reinterpret_cast<std::uint8_t*>(&msg_len), kMsgHeaderBytes);
                const std::size_t frame_size = kMsgHeaderBytes + static_cast<std::size_t>(msg_len);

                if (avail >= frame_size)
                {
                    // Full message present — consume it.
                    s->skip(kMsgHeaderBytes);  // advance past the header

                    if (static_cast<std::size_t>(msg_len) <= max_len)
                    {
                        // Caller-supplied buffer is large enough → copy all payload.
                        s->read(static_cast<std::uint8_t*>(buf), static_cast<std::size_t>(msg_len));
                    }
                    else
                    {
                        // Truncate: copy max_len bytes, discard the rest.
                        s->read(static_cast<std::uint8_t*>(buf), max_len);
                        s->skip(static_cast<std::size_t>(msg_len) - max_len);
                    }

                    osal::detail::check_buffer_wake(osal_semaphore_give(&s->space_sem));  // notify producer

                    // If more complete messages are still queued, re-arm data_sem so
                    // the next caller (or this caller in a loop) does not have to wait.
                    if (s->available() >= kMsgHeaderBytes)
                    {
                        osal::detail::check_buffer_wake(osal_semaphore_give(&s->data_sem));
                    }
                    return std::min(static_cast<std::size_t>(msg_len), max_len);
                }
                // Header visible but payload not yet written — fall through to wait.
            }

            const auto remaining = deadline.remaining();
            if (remaining == osal::NO_WAIT)
            {
                return 0U;
            }

            if (const auto waited = osal_semaphore_take(&s->data_sem, remaining); !waited.ok())
            {
                return 0U;
            }
        }
    }

    std::size_t osal_message_buffer_receive_isr(osal::active_traits::message_buffer_handle_t* handle, void* buf,
                                                std::size_t max_len) noexcept
    {
        if (!handle || !handle->native || !buf || max_len == 0U) [[unlikely]]
        {
            return 0U;
        }
        auto* s = static_cast<emu_mb_obj*>(handle->native);

        const std::size_t avail = s->available();
        if (avail < kMsgHeaderBytes)
        {
            return 0U;
        }

        osal_mb_length_t msg_len = 0U;
        s->peek(reinterpret_cast<std::uint8_t*>(&msg_len), kMsgHeaderBytes);
        const std::size_t frame_size = kMsgHeaderBytes + static_cast<std::size_t>(msg_len);
        if (avail < frame_size)
        {
            return 0U;
        }  // incomplete frame

        s->skip(kMsgHeaderBytes);

        if (static_cast<std::size_t>(msg_len) <= max_len)
        {
            s->read(static_cast<std::uint8_t*>(buf), static_cast<std::size_t>(msg_len));
        }
        else
        {
            s->read(static_cast<std::uint8_t*>(buf), max_len);
            s->skip(static_cast<std::size_t>(msg_len) - max_len);
        }
        osal::detail::check_buffer_wake(osal_semaphore_give_isr(&s->space_sem));
        return std::min(static_cast<std::size_t>(msg_len), max_len);
    }

    // ---------------------------------------------------------------------------
    // Query + Reset
    // ---------------------------------------------------------------------------

    std::size_t osal_message_buffer_available(const osal::active_traits::message_buffer_handle_t* handle) noexcept
    {
        if (!handle || !handle->native) [[unlikely]]
        {
            return 0U;
        }
        const auto*       s     = static_cast<const emu_mb_obj*>(handle->native);
        const std::size_t avail = s->available();
        // Return the number of bytes in the first complete message, or 0 if none.
        if (avail < kMsgHeaderBytes)
        {
            return 0U;
        }
        osal_mb_length_t msg_len = 0U;
        s->peek(reinterpret_cast<std::uint8_t*>(&msg_len), kMsgHeaderBytes);
        const std::size_t frame_size = kMsgHeaderBytes + static_cast<std::size_t>(msg_len);
        return (avail >= frame_size) ? static_cast<std::size_t>(msg_len) : 0U;
    }

    // Computed as `max(0, ring_free - kMsgHeaderBytes)` where `kMsgHeaderBytes` is 2.
    std::size_t osal_message_buffer_free_space(const osal::active_traits::message_buffer_handle_t* handle) noexcept
    {
        if (!handle || !handle->native) [[unlikely]]
        {
            return 0U;
        }
        const auto*       s = static_cast<const emu_mb_obj*>(handle->native);
        const std::size_t f = s->free_space();
        // A message of size m requires kMsgHeaderBytes + m bytes, so the usable
        // payload capacity is max(0, free - kMsgHeaderBytes).
        return (f > kMsgHeaderBytes) ? (f - kMsgHeaderBytes) : 0U;
    }

    osal::result osal_message_buffer_reset(osal::active_traits::message_buffer_handle_t* handle) noexcept
    {
        if (!handle || !handle->native) [[unlikely]]
        {
            return osal::error_code::not_initialized;
        }
        auto* s = static_cast<emu_mb_obj*>(handle->native);
        s->tail.store(s->head.load(std::memory_order_acquire), std::memory_order_release);
        return osal::ok();
    }
