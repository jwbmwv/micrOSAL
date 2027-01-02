// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file emulated_memory_pool.inl
/// @brief Portable emulated memory-pool implementation.
/// @details Uses the OSAL's own extern "C" primitives (mutex, semaphore) so the
///          same code works on every backend that implements those primitives.
///          #include this file inside the `extern "C"` block of any backend .cpp
///          that does NOT have a native fixed-size block pool API.
///
///          The implementation uses a bitmap to track free/allocated blocks and
///          a counting semaphore for blocking (timed) allocation.  Allocation
///          scans the bitmap for a free bit; deallocation computes the block
///          index from the pointer and clears the bit.
///
///          Prerequisites at the point of inclusion:
///          - <microsal/microsal.hpp> already included with the correct OSAL_BACKEND_*
///          - osal_mutex_*, osal_semaphore_* already defined
///

#pragma once
#include "emulated_support.inl"

#include <microsal/detail/atomic_compat.hpp>
#include <cstdint>
#include <cstring>

// ---------------------------------------------------------------------------
// Memory pool (emulated — bitmap + OSAL mutex + counting semaphore)
// ---------------------------------------------------------------------------

#ifndef OSAL_EMULATED_MPOOL_POOL_SIZE
/// @brief Maximum number of emulated memory pools that can exist concurrently.
#define OSAL_EMULATED_MPOOL_POOL_SIZE 8U
#endif

#ifndef OSAL_EMULATED_MPOOL_MAX_PROBE_TICKS
/// @brief Maximum wait before checking for permits deferred by a failed rollback.
#define OSAL_EMULATED_MPOOL_MAX_PROBE_TICKS 16U
#endif
static_assert(OSAL_EMULATED_MPOOL_MAX_PROBE_TICKS > 0 && OSAL_EMULATED_MPOOL_MAX_PROBE_TICKS < microsal::WAIT_FOREVER);

#ifndef OSAL_EMULATED_MPOOL_MAX_BLOCKS
/// @brief Maximum number of blocks any single emulated memory pool can manage.
///        Determines the bitmap array size.  ceil(MAX_BLOCKS/32) uint32_t words
///        are reserved per pool object.
#define OSAL_EMULATED_MPOOL_MAX_BLOCKS 256U
#endif

namespace  // anonymous — internal to the including TU
{

static constexpr std::size_t kMpoolBitmapWords = (OSAL_EMULATED_MPOOL_MAX_BLOCKS + 31U) / 32U;

using pool_count = std::conditional_t<(OSAL_EMULATED_MPOOL_MAX_BLOCKS <= UINT16_MAX), std::uint16_t, std::size_t>;

struct emulated_pool_obj
{
    std::uint8_t*           buffer;                     ///< Caller-supplied backing storage.
    std::size_t             block_size;                 ///< Size of each block in bytes.
    std::uint32_t           bitmap[kMpoolBitmapWords];  ///< 1 = allocated, 0 = free.
    pool_count              block_count;                ///< Total number of blocks.
    pool_count              first_word;                 ///< All earlier words are full.
    std::atomic<pool_count> deferred;                   ///< Free permits that could not be posted on rollback.
    pool_count              available;                  ///< Current number of free blocks.

    microsal::active_traits::mutex_handle_t     guard;  ///< Protects bitmap + available.
    microsal::active_traits::semaphore_handle_t sem;    ///< Counting sem — free block count.
};

static emulated_pool_obj emu_mpool_pool[OSAL_EMULATED_MPOOL_POOL_SIZE]{};
static emu_slot_pool<emu_mpool_pool, microsal::diagnostic_resource::emulated_memory_pool> emu_mpool_slots;

static unsigned pool_first_free_bit(std::uint32_t free_mask) noexcept
{
#if defined(__GNUC__) || defined(__clang__)
    return static_cast<unsigned>(__builtin_ctz(free_mask));
#else
    unsigned bit = 0U;
    while ((free_mask & 1U) == 0U)
    {
        free_mask >>= 1U;
        ++bit;
    }
    return bit;
#endif
}

/// Find the first zero bit in the bitmap and set it.  Returns the block index,
/// or block_count if none is free (should not happen when called under sem).
static std::size_t pool_bitmap_alloc(emulated_pool_obj* p) noexcept
{
    for (std::size_t w = p->first_word; w * 32U < p->block_count; ++w)
    {
        const std::uint32_t free_mask = static_cast<std::uint32_t>(~p->bitmap[w]);
        if (free_mask != 0U)
        {
            const unsigned    b   = pool_first_free_bit(free_mask);
            const std::size_t idx = w * 32U + b;
            p->bitmap[w] |= (std::uint32_t{1} << b);
            // Leave the cursor on a just-filled word for immediate reuse.
            p->first_word = static_cast<pool_count>(w);
            --p->available;
            return idx;
        }
    }
    return p->block_count;
}

/// Clear the bit for block @p idx.
static void pool_bitmap_free(emulated_pool_obj* p, std::size_t idx) noexcept
{
    const std::size_t w = idx / 32U;
    const unsigned    b = static_cast<unsigned>(idx % 32U);
    p->bitmap[w] &= ~(1U << b);
    if (w < p->first_word)
    {
        p->first_word = static_cast<pool_count>(w);
    }
    ++p->available;
}

}  // anonymous namespace

// --- public extern "C" functions -------------------------------------------

// Uses a bitmap to track free blocks and a counting semaphore for timed
// allocation.  No dynamic allocation is performed by the pool itself.
microsal::result osal_memory_pool_create(microsal::active_traits::memory_pool_handle_t* handle, void* buffer,
                                         std::size_t buf_bytes, std::size_t block_size, std::size_t block_count,
                                         const char* /*name*/) noexcept
{
    if (!handle || !buffer || block_size == 0 || block_count == 0) [[unlikely]]
    {
        return microsal::error_code::invalid_argument;
    }
    if (block_count > (buf_bytes / block_size)) [[unlikely]]
    {
        return microsal::error_code::invalid_argument;
    }

    auto* pool = emu_mpool_slots.acquire();
    if (!pool)
    {
        return microsal::error_code::out_of_resources;
    }

    pool->buffer     = static_cast<std::uint8_t*>(buffer);
    pool->block_size = block_size;
    pool->deferred.store(0U, std::memory_order_relaxed);
    pool->first_word = 0U;
    if (block_count > OSAL_EMULATED_MPOOL_MAX_BLOCKS)
    {
        emu_mpool_slots.release(pool);
        return microsal::error_code::invalid_argument;
    }
    pool->block_count = static_cast<pool_count>(block_count);
    pool->available   = pool->block_count;
    const auto words  = (block_count + 31U) / 32U;
    std::memset(pool->bitmap, 0, words * sizeof(std::uint32_t));
    // Mark padding occupied once, outside the allocation path.
    if (const auto tail = block_count % 32U; tail != 0U)
    {
        pool->bitmap[words - 1U] = UINT32_MAX << tail;
    }

    // Create the mutex (non-recursive).
    if (!osal_mutex_create(&pool->guard, false).ok())
    {
        emu_mpool_slots.release(pool);
        return microsal::error_code::out_of_resources;
    }

    // Counting semaphore — initial = block_count, max = block_count.
    if (!osal_semaphore_create(&pool->sem, static_cast<unsigned>(block_count), static_cast<unsigned>(block_count)).ok())
    {
        microsal::detail::report_unchecked_failure("creation rollback", osal_mutex_destroy(&pool->guard));
        emu_mpool_slots.release(pool);
        return microsal::error_code::out_of_resources;
    }

    handle->native = pool;
    return microsal::ok();
}

microsal::result osal_memory_pool_destroy(microsal::active_traits::memory_pool_handle_t* handle) noexcept
{
    if (!handle || !handle->native) [[unlikely]]
    {
        return microsal::ok();
    }
    auto* pool = static_cast<emulated_pool_obj*>(handle->native);

    if (pool->sem.native)
    {
        if (const auto result = osal_semaphore_destroy(&pool->sem); !result.ok())
        {
            return result;
        }
    }
    if (pool->guard.native)
    {
        if (const auto result = osal_mutex_destroy(&pool->guard); !result.ok())
        {
            return result;
        }
    }
    emu_mpool_slots.release(pool);
    handle->native = nullptr;
    return microsal::ok();
}

// A failed timed rollback cannot touch the guarded bitmap. Transfer its
// permit to the next allocator instead. The two permit sources are disjoint.
static bool pool_claim_deferred(emulated_pool_obj* pool) noexcept
{
    auto count = pool->deferred.load(std::memory_order_relaxed);
    while (count != 0U)
    {
        if (pool->deferred.compare_exchange_weak(count, count - 1U, std::memory_order_relaxed))
        {
            return true;
        }
    }
    return false;
}

static void* pool_claim_locked(emulated_pool_obj* pool) noexcept
{
    const auto idx = pool_bitmap_alloc(pool);
    if (idx >= pool->block_count)
    {
        microsal::detail::sync_failure("pool permit mismatch", microsal::error_code::underflow);
    }
    microsal::detail::require_ownership(osal_mutex_unlock(&pool->guard));
    return pool->buffer + idx * pool->block_size;
}

void* osal_memory_pool_allocate(microsal::active_traits::memory_pool_handle_t* handle) noexcept
{
    if (!handle || !handle->native) [[unlikely]]
    {
        return nullptr;
    }
    auto* pool = static_cast<emulated_pool_obj*>(handle->native);
    // Never consume a permit before a fallible nonblocking guard acquisition.
    if (!osal_mutex_try_lock(&pool->guard).ok())
    {
        return nullptr;
    }
    if (!pool_claim_deferred(pool) && !osal_semaphore_try_take(&pool->sem).ok())
    {
        microsal::detail::require_ownership(osal_mutex_unlock(&pool->guard));
        return nullptr;
    }
    return pool_claim_locked(pool);
}

void* osal_memory_pool_allocate_timed(microsal::active_traits::memory_pool_handle_t* handle,
                                      microsal::tick_t                               timeout_ticks) noexcept
{
    if (!handle || !handle->native) [[unlikely]]
    {
        return nullptr;
    }
    auto* pool = static_cast<emulated_pool_obj*>(handle->native);

    if (timeout_ticks == microsal::NO_WAIT)
    {
        return osal_memory_pool_allocate(handle);
    }

    // A failed rollback post cannot wake an existing semaphore sleeper.
    // Bound each sleep so even an infinite wait observes deferred permits.
    constexpr microsal::tick_t probe_ticks = OSAL_EMULATED_MPOOL_MAX_PROBE_TICKS;
    const emu_deadline         deadline{timeout_ticks};
    auto                       remaining = timeout_ticks;
    while (!pool_claim_deferred(pool))
    {
        const auto wait  = remaining < probe_ticks ? remaining : probe_ticks;
        const auto taken = osal_semaphore_take(&pool->sem, wait);
        if (taken.ok())
        {
            break;
        }
        if (taken != microsal::error_code::timeout)
        {
            return nullptr;
        }
        remaining = deadline.remaining();
        if (remaining == microsal::NO_WAIT)
        {
            // A permit deferred during the last sleep still gets an immediate guard check.
            if (!pool_claim_deferred(pool))
            {
                return nullptr;
            }
            break;
        }
    }
    remaining = deadline.remaining();
    if (!osal_mutex_lock(&pool->guard, remaining).ok())
    {
        // Retry a transient post failure so an existing sleeper can proceed.
        if (!osal_semaphore_give(&pool->sem).ok() && !osal_semaphore_give(&pool->sem).ok())
        {
            pool->deferred.fetch_add(1U, std::memory_order_relaxed);
        }
        return nullptr;
    }
    return pool_claim_locked(pool);
}

// Validates that block is pointer-aligned within the pool's backing
// buffer and not already free (double-free detection).
microsal::result osal_memory_pool_deallocate(microsal::active_traits::memory_pool_handle_t* handle,
                                             void*                                          block) noexcept
{
    if (!handle || !handle->native || !block) [[unlikely]]
    {
        return microsal::error_code::invalid_argument;
    }
    auto* pool = static_cast<emulated_pool_obj*>(handle->native);

    const std::size_t pool_bytes     = pool->block_count * pool->block_size;
    const auto        buffer_address = reinterpret_cast<std::uintptr_t>(pool->buffer);
    const auto        block_address  = reinterpret_cast<std::uintptr_t>(block);
    if (block_address < buffer_address || (block_address - buffer_address) >= pool_bytes)
    {
        return microsal::error_code::invalid_argument;
    }

    const std::size_t offset = static_cast<std::size_t>(block_address - buffer_address);
    if (offset % pool->block_size != 0)
    {
        return microsal::error_code::invalid_argument;  // Not block-aligned.
    }

    const std::size_t idx = offset / pool->block_size;

    if (const auto locked = osal_mutex_lock(&pool->guard, microsal::WAIT_FOREVER); !locked.ok())
    {
        return locked;
    }
    const emu_scoped_unlock release{pool->guard};
    const std::size_t       w = idx / 32U;
    const unsigned          b = static_cast<unsigned>(idx % 32U);
    if ((pool->bitmap[w] & (1U << b)) == 0U)
    {
        // Double-free detected.
        return microsal::error_code::invalid_argument;
    }
    // A woken allocator must acquire this guard before inspecting the bitmap.
    // On a failed post the caller still owns the block and can retry.
    const auto posted = osal_semaphore_give(&pool->sem);
    if (posted.ok())
    {
        pool_bitmap_free(pool, idx);
    }
    return posted;
}

std::size_t osal_memory_pool_available(const microsal::active_traits::memory_pool_handle_t* handle) noexcept
{
    if (!handle || !handle->native) [[unlikely]]
    {
        return 0U;
    }
    auto* pool = static_cast<emulated_pool_obj*>(handle->native);
    if (!osal_mutex_lock(&pool->guard, microsal::WAIT_FOREVER).ok())
    {
        return 0U;
    }
    const emu_scoped_unlock release{pool->guard};
    const std::size_t       available = pool->available;
    return available;
}
