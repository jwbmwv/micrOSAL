// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

#pragma once

// Backends include emulated primitives inside extern "C".
extern "C++"
{
#include <microsal/detail/atomic_compat.hpp>

    namespace
    {
    // Use the caller's original tick budget across guard acquisition and retries.
    class emu_deadline
    {
    public:
        explicit emu_deadline(microsal::tick_t timeout) noexcept
            : timeout_(timeout), start_(finite() ? osal_clock_ticks() : 0U)
        {
        }

        [[nodiscard]] microsal::tick_t remaining() const noexcept
        {
            if (!finite())
            {
                return timeout_;
            }
            const microsal::tick_t elapsed = osal_clock_ticks() - start_;  // modular subtraction
            return elapsed >= timeout_ ? microsal::NO_WAIT : static_cast<microsal::tick_t>(timeout_ - elapsed);
        }

    private:
        bool finite() const noexcept { return timeout_ != microsal::NO_WAIT && timeout_ != microsal::WAIT_FOREVER; }
        microsal::tick_t timeout_;
        microsal::tick_t start_;
    };

    // Adopt an already acquired internal mutex. Wait operations restore ownership
    // before returning. Code that transfers ownership explicitly uses manual release.
    class emu_scoped_unlock
    {
    public:
        explicit emu_scoped_unlock(microsal::active_traits::mutex_handle_t& mutex) noexcept : mutex_(mutex) {}
        emu_scoped_unlock(const emu_scoped_unlock&)            = delete;
        emu_scoped_unlock& operator=(const emu_scoped_unlock&) = delete;
        ~emu_scoped_unlock() noexcept { microsal::detail::require_ownership(osal_mutex_unlock(&mutex_)); }

    private:
        microsal::active_traits::mutex_handle_t& mutex_;
    };

    // Keep occupancy separate from the control array so slot size and alignment
    // stay independent of the atomic flags. Neither array needs dynamic allocation.
    template<auto& Storage, microsal::diagnostic_resource Resource = microsal::diagnostic_resource::count>
    class emu_slot_pool
    {
        static constexpr std::size_t capacity = sizeof(Storage) / sizeof(Storage[0]);
        static constexpr bool        tracked =
            microsal::diagnostics_enabled && Resource != microsal::diagnostic_resource::count;
        using pointer = decltype(&Storage[0]);
        std::atomic_bool used_[capacity]{};

    public:
        [[nodiscard]] pointer acquire() noexcept
        {
            if constexpr (tracked)
            {
                microsal::diagnostics(Resource).set_capacity(capacity);
            }
            for (std::size_t i = 0; i < capacity; ++i)
            {
                if (!used_[i].load(std::memory_order_relaxed) && !used_[i].exchange(true, std::memory_order_acquire))
                {
                    if constexpr (tracked)
                    {
                        microsal::diagnostics(Resource).acquire();
                    }
                    return &Storage[i];
                }
            }
            return nullptr;
        }

        // Only objects returned by this pool can be released here.
        void release(pointer object) noexcept
        {
            if constexpr (tracked)
            {
                microsal::diagnostics(Resource).release();
            }
            used_[static_cast<std::size_t>(object - Storage)].store(false, std::memory_order_release);
        }
    };
    }  // namespace
}
