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

    struct emu_sb_obj
    {
        std::uint8_t* buf;        ///< Caller-supplied storage (capacity+1 bytes).
        std::size_t   ring_size;  ///< = capacity + 1 (one sentinel slot).
        std::size_t   capacity;   ///< = N (usable bytes).
        std::size_t   trigger;    ///< Bytes-available threshold to wake consumer.

        /// @brief Write index — producer-owned.  Range [0, ring_size).
        std::atomic<std::size_t> head;
        /// @brief Read index — consumer-owned.  Range [0, ring_size).
        std::atomic<std::size_t> tail;

        /// @brief Binary semaphore (max=1): given by producer; taken by consumer.
        osal::active_traits::semaphore_handle_t data_sem;
        /// @brief Binary semaphore (max=1): given by consumer; taken by producer.
        osal::active_traits::semaphore_handle_t space_sem;
    };

    static_assert(OSAL_EMULATED_STREAM_BUFFER_POOL_SIZE > 0U, "Stream buffer pool must not be empty.");
    static emu_sb_obj       emu_sb_pool[OSAL_EMULATED_STREAM_BUFFER_POOL_SIZE];
    static std::atomic_bool emu_sb_used[OSAL_EMULATED_STREAM_BUFFER_POOL_SIZE];

    static emu_sb_obj* emu_sb_acquire() noexcept
    {
        for (std::size_t i = 0U; i < OSAL_EMULATED_STREAM_BUFFER_POOL_SIZE; ++i)
        {
            if (!emu_sb_used[i].exchange(true, std::memory_order_acq_rel))
            {
                return &emu_sb_pool[i];
            }
        }
        return nullptr;
    }

    static void emu_sb_release(emu_sb_obj* p) noexcept
    {
        for (std::size_t i = 0U; i < OSAL_EMULATED_STREAM_BUFFER_POOL_SIZE; ++i)
        {
            if (&emu_sb_pool[i] == p)
            {
                emu_sb_used[i].store(false, std::memory_order_release);
                return;
            }
        }
    }

    // ---------------------------------------------------------------------------
    // SPSC ring helpers  (identical acquire/release contract to ring_buffer.hpp)
    // ---------------------------------------------------------------------------

    // Note: Safe to call from consumer or observer thread.
    static std::size_t sb_available(const emu_sb_obj* s) noexcept
    {
        const std::size_t h = s->head.load(std::memory_order_acquire);
        const std::size_t t = s->tail.load(std::memory_order_acquire);
        return (h >= t) ? (h - t) : (s->ring_size - t + h);
    }

    static std::size_t sb_free(const emu_sb_obj* s) noexcept
    {
        return s->capacity - sb_available(s);
    }

    // Precondition: sb_free(s) >= len.  Call only from the producer.
    static void sb_write(emu_sb_obj* s, const std::uint8_t* data, std::size_t len) noexcept
    {
        std::size_t       h     = s->head.load(std::memory_order_relaxed);
        const std::size_t first = std::min(len, s->ring_size - h);
        std::memcpy(s->buf + h, data, first);
        if (first < len)
        {
            std::memcpy(s->buf, data + first, len - first);
        }
        h = (h + len < s->ring_size) ? (h + len) : (h + len - s->ring_size);
        s->head.store(h, std::memory_order_release);
    }

    // Precondition: sb_available(s) >= len.  Call only from the consumer.
    static void sb_read(emu_sb_obj* s, std::uint8_t* buf, std::size_t len) noexcept
    {
        std::size_t       t     = s->tail.load(std::memory_order_relaxed);
        const std::size_t first = std::min(len, s->ring_size - t);
        std::memcpy(buf, s->buf + t, first);
        if (first < len)
        {
            std::memcpy(buf + first, s->buf, len - first);
        }
        t = (t + len < s->ring_size) ? (t + len) : (t + len - s->ring_size);
        s->tail.store(t, std::memory_order_release);
    }

    // Precondition: sb_available(s) >= len.  Call only from the consumer.
    [[maybe_unused]] static void sb_skip(emu_sb_obj* s, std::size_t len) noexcept
    {
        std::size_t t = s->tail.load(std::memory_order_relaxed);
        t             = (t + len < s->ring_size) ? (t + len) : (t + len - s->ring_size);
        s->tail.store(t, std::memory_order_release);
    }

    // Precondition: sb_available(s) >= len.  Call only from the consumer.
    [[maybe_unused]] static void sb_peek(const emu_sb_obj* s, std::uint8_t* buf, std::size_t len) noexcept
    {
        const std::size_t t     = s->tail.load(std::memory_order_relaxed);
        const std::size_t first = std::min(len, s->ring_size - t);
        std::memcpy(buf, s->buf + t, first);
        if (first < len)
        {
            std::memcpy(buf + first, s->buf, len - first);
        }
    }

    }  // anonymous namespace

    // ---------------------------------------------------------------------------
    // C-linkage stream buffer functions
    // ---------------------------------------------------------------------------

    // Uses a lock-free SPSC byte ring with binary semaphores for blocking
    // I/O and ISR-safe signalling.  The caller must supply capacity + 1
    // bytes of storage to accommodate the ring sentinel slot.
    osal::result osal_stream_buffer_create(osal::active_traits::stream_buffer_handle_t* handle, void* buffer,
                                           std::size_t capacity, std::size_t trigger_level) noexcept
    {
        if (!handle || !buffer || capacity == 0U || capacity == SIZE_MAX || trigger_level > capacity) [[unlikely]]
        {
            return osal::error_code::invalid_argument;
        }

        emu_sb_obj* s = emu_sb_acquire();
        if (!s)
        {
            return osal::error_code::out_of_resources;
        }

        s->buf       = static_cast<std::uint8_t*>(buffer);
        s->ring_size = capacity + 1U;
        s->capacity  = capacity;
        s->trigger   = (trigger_level == 0U) ? 1U : trigger_level;
        s->head.store(0U, std::memory_order_relaxed);
        s->tail.store(0U, std::memory_order_relaxed);

        // Binary semaphores — max_count = 1, both start empty.
        const auto data_status = osal_semaphore_create(&s->data_sem, 0U, 1U);
        if (!data_status.ok())
        {
            emu_sb_release(s);
            return data_status;
        }
        const auto space_status = osal_semaphore_create(&s->space_sem, 0U, 1U);
        if (!space_status.ok())
        {
            (void)osal_semaphore_destroy(&s->data_sem);
            emu_sb_release(s);
            return space_status;
        }

        handle->native = s;
        return osal::ok();
    }

    osal::result osal_stream_buffer_destroy(osal::active_traits::stream_buffer_handle_t* handle) noexcept
    {
        if (!handle || !handle->native) [[unlikely]]
        {
            return osal::error_code::not_initialized;
        }
        auto* s = static_cast<emu_sb_obj*>(handle->native);
        (void)osal_semaphore_destroy(&s->data_sem);
        (void)osal_semaphore_destroy(&s->space_sem);
        emu_sb_release(s);
        handle->native = nullptr;
        return osal::ok();
    }

    // ---------------------------------------------------------------------------
    // Send (producer)
    // ---------------------------------------------------------------------------

    osal::result osal_stream_buffer_send(osal::active_traits::stream_buffer_handle_t* handle, const void* data,
                                         std::size_t len, osal::tick_t timeout_ticks) noexcept
    {
        if (!handle || !handle->native) [[unlikely]]
        {
            return osal::error_code::not_initialized;
        }
        if (!data || len == 0U) [[unlikely]]
        {
            return osal::error_code::invalid_argument;
        }
        auto* s = static_cast<emu_sb_obj*>(handle->native);
        if (len > s->capacity)
        {
            return osal::error_code::invalid_argument;
        }

        const osal::tick_t start = timeout_ticks == osal::NO_WAIT ? 0U : osal_clock_ticks();

        while (true)
        {
            if (sb_free(s) >= len)
            {
                sb_write(s, static_cast<const std::uint8_t*>(data), len);
                (void)osal_semaphore_give(&s->data_sem);  // wake consumer; idempotent if binary
                return osal::ok();
            }

            if (timeout_ticks == osal::NO_WAIT)
            {
                return osal::error_code::timeout;
            }

            const osal::tick_t elapsed = osal_clock_ticks() - start;  // wrap-safe
            if (timeout_ticks != osal::WAIT_FOREVER && elapsed >= timeout_ticks)
            {
                return osal::error_code::timeout;
            }
            const osal::tick_t remaining =
                (timeout_ticks == osal::WAIT_FOREVER) ? osal::WAIT_FOREVER : (timeout_ticks - elapsed);

            (void)osal_semaphore_take(&s->space_sem, remaining);
        }
    }

    osal::result osal_stream_buffer_send_isr(osal::active_traits::stream_buffer_handle_t* handle, const void* data,
                                             std::size_t len) noexcept
    {
        if (!handle || !handle->native) [[unlikely]]
        {
            return osal::error_code::not_initialized;
        }
        if (!data || len == 0U) [[unlikely]]
        {
            return osal::error_code::invalid_argument;
        }
        auto* s = static_cast<emu_sb_obj*>(handle->native);
        if (len > s->capacity)
        {
            return osal::error_code::invalid_argument;
        }
        if (sb_free(s) < len)
        {
            return osal::error_code::timeout;
        }

        sb_write(s, static_cast<const std::uint8_t*>(data), len);
        (void)osal_semaphore_give_isr(&s->data_sem);
        return osal::ok();
    }

    // ---------------------------------------------------------------------------
    // Receive (consumer)
    // ---------------------------------------------------------------------------

    std::size_t osal_stream_buffer_receive(osal::active_traits::stream_buffer_handle_t* handle, void* buf,
                                           std::size_t max_len, osal::tick_t timeout_ticks) noexcept
    {
        if (!handle || !handle->native || !buf || max_len == 0U) [[unlikely]]
        {
            return 0U;
        }
        auto* s = static_cast<emu_sb_obj*>(handle->native);

        const osal::tick_t start = timeout_ticks == osal::NO_WAIT ? 0U : osal_clock_ticks();

        while (true)
        {
            const std::size_t avail = sb_available(s);
            if (avail >= s->trigger)
            {
                const std::size_t n = std::min(avail, max_len);
                sb_read(s, static_cast<std::uint8_t*>(buf), n);
                (void)osal_semaphore_give(&s->space_sem);  // wake producer; idempotent if binary
                return n;
            }

            if (timeout_ticks == osal::NO_WAIT)
            {
                return 0U;
            }

            const osal::tick_t elapsed = osal_clock_ticks() - start;  // wrap-safe
            if (timeout_ticks != osal::WAIT_FOREVER && elapsed >= timeout_ticks)
            {
                return 0U;
            }
            const osal::tick_t remaining =
                (timeout_ticks == osal::WAIT_FOREVER) ? osal::WAIT_FOREVER : (timeout_ticks - elapsed);

            (void)osal_semaphore_take(&s->data_sem, remaining);
        }
    }

    std::size_t osal_stream_buffer_receive_isr(osal::active_traits::stream_buffer_handle_t* handle, void* buf,
                                               std::size_t max_len) noexcept
    {
        if (!handle || !handle->native || !buf || max_len == 0U) [[unlikely]]
        {
            return 0U;
        }
        auto* s = static_cast<emu_sb_obj*>(handle->native);

        const std::size_t avail = sb_available(s);
        if (avail < s->trigger)
        {
            return 0U;
        }

        const std::size_t n = std::min(avail, max_len);
        sb_read(s, static_cast<std::uint8_t*>(buf), n);
        (void)osal_semaphore_give_isr(&s->space_sem);
        return n;
    }

    // ---------------------------------------------------------------------------
    // Query
    // ---------------------------------------------------------------------------

    std::size_t osal_stream_buffer_available(const osal::active_traits::stream_buffer_handle_t* handle) noexcept
    {
        if (!handle || !handle->native) [[unlikely]]
        {
            return 0U;
        }
        return sb_available(static_cast<const emu_sb_obj*>(handle->native));
    }

    std::size_t osal_stream_buffer_free_space(const osal::active_traits::stream_buffer_handle_t* handle) noexcept
    {
        if (!handle || !handle->native) [[unlikely]]
        {
            return 0U;
        }
        return sb_free(static_cast<const emu_sb_obj*>(handle->native));
    }

    // ---------------------------------------------------------------------------
    // Reset
    // ---------------------------------------------------------------------------

    osal::result osal_stream_buffer_reset(osal::active_traits::stream_buffer_handle_t* handle) noexcept
    {
        if (!handle || !handle->native) [[unlikely]]
        {
            return osal::error_code::not_initialized;
        }
        auto* s = static_cast<emu_sb_obj*>(handle->native);
        // Flush by advancing tail to head — consumer discards all pending data.
        s->tail.store(s->head.load(std::memory_order_acquire), std::memory_order_release);
        return osal::ok();
    }
