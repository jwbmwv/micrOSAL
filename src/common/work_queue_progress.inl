// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

#pragma once

// Single FIFO worker. All accesses are protected by the queue mutex.
// Accepted items form a sequence. Only the pending suffix can be cancelled.
// While a callback is running, defer retiring that suffix until it returns.
struct work_queue_progress
{
    std::uint64_t submitted{};
    std::uint64_t retired{};

    [[nodiscard]] bool reached(std::uint64_t target) const noexcept
    {
        // Modular comparison assumes less than half a sequence space between
        // a snapshot and the last observation by its waiter.
        return (retired - target) < (std::uint64_t{1} << 63U);
    }

    // Distances are relative to retired. A cancellation can advance it by
    // more than one. A stale minimum after timeout only causes an early wake.
    static void register_flush(unsigned& distance, std::uint64_t remaining) noexcept
    {
        if (distance == 0U || remaining < distance)
        {
            distance = remaining > ~0U ? ~0U : static_cast<unsigned>(remaining);
        }
    }

    bool complete(std::size_t pending, unsigned& distance) noexcept
    {
        const auto previous = retired;
        retired             = submitted - pending;
        if (distance == 0U)
        {
            return false;
        }
        const auto advanced = retired - previous;
        if (advanced >= distance)
        {
            distance = 0U;
            return true;
        }
        distance -= static_cast<unsigned>(advanced);
        return false;
    }

    [[nodiscard]] bool cancel(std::size_t pending) noexcept
    {
        // An outstanding prefix means the worker is still executing.
        if (pending == 0U || submitted - retired != pending)
        {
            return false;
        }
        retired = submitted;
        return true;
    }
};
