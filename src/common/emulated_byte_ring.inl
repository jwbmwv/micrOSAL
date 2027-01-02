// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include "emulated_support.inl"

namespace
{
// Single producer and single consumer. The extra sentinel byte distinguishes
// full from empty. Copies never publish a partially written message.
struct emu_byte_ring
{
    std::uint8_t*                               buf;
    std::size_t                                 ring_size;
    std::atomic<std::size_t>                    head;
    std::atomic<std::size_t>                    tail;
    microsal::active_traits::semaphore_handle_t data_sem;
    microsal::active_traits::semaphore_handle_t space_sem;

    microsal::result initialize(void* storage, std::size_t bytes) noexcept
    {
        buf       = static_cast<std::uint8_t*>(storage);
        ring_size = bytes + 1U;
        head.store(0U, std::memory_order_relaxed);
        tail.store(0U, std::memory_order_relaxed);
        if (const auto data = osal_semaphore_create(&data_sem, 0U, 1U); !data.ok())
        {
            return data;
        }
        const auto space = osal_semaphore_create(&space_sem, 0U, 1U);
        if (!space.ok())
        {
            microsal::detail::report_unchecked_failure("creation rollback", osal_semaphore_destroy(&data_sem));
        }
        return space;
    }

    microsal::result close() noexcept
    {
        if (data_sem.native)
        {
            if (const auto status = osal_semaphore_destroy(&data_sem); !status.ok())
            {
                return status;
            }
        }
        return space_sem.native ? osal_semaphore_destroy(&space_sem) : microsal::ok();
    }

    std::size_t capacity() const noexcept { return ring_size - 1U; }

    std::size_t available() const noexcept
    {
        const auto h = head.load(std::memory_order_acquire);
        const auto t = tail.load(std::memory_order_acquire);
        return h >= t ? h - t : ring_size - t + h;
    }

    std::size_t free_space() const noexcept { return capacity() - available(); }

    // Transfers fit within capacity. Subtract before adding to avoid overflow.
    std::size_t advance(std::size_t index, std::size_t len) const noexcept
    {
        const auto end = ring_size - index;
        return len < end ? index + len : len - end;
    }

    std::size_t copy_in(std::size_t index, const std::uint8_t* data, std::size_t len) noexcept
    {
        const auto first = std::min(len, ring_size - index);
        std::memcpy(buf + index, data, first);
        if (first < len)
        {
            std::memcpy(buf, data + first, len - first);
        }
        return advance(index, len);
    }

    void write(const std::uint8_t* data, std::size_t len) noexcept
    {
        const auto h = head.load(std::memory_order_relaxed);
        head.store(copy_in(h, data, len), std::memory_order_release);
    }

    std::size_t copy_out(std::size_t index, std::uint8_t* dest, std::size_t len) const noexcept
    {
        const auto first = std::min(len, ring_size - index);
        std::memcpy(dest, buf + index, first);
        if (first < len)
        {
            std::memcpy(dest + first, buf, len - first);
        }
        return advance(index, len);
    }

    std::size_t peek(std::uint8_t* dest, std::size_t len) const noexcept
    {
        return copy_out(tail.load(std::memory_order_relaxed), dest, len);
    }

    void read(std::uint8_t* dest, std::size_t len) noexcept { tail.store(peek(dest, len), std::memory_order_release); }
};
}  // namespace
