// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file test_memory_pool.cpp
/// @brief Tests for microsal::memory_pool (fixed-size block allocator).
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include <microsal/microsal.hpp>
#include <cstring>
#include <limits>

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

TEST_CASE("memory_pool: construction succeeds")
{
    alignas(std::size_t) static std::uint8_t buf[sizeof(std::size_t) * 8];
    microsal::memory_pool                    pool{buf, sizeof(buf), sizeof(std::size_t), 8, "test"};
    CHECK(pool.valid());
}

TEST_CASE("memory_pool: config construction succeeds")
{
    alignas(std::size_t) static std::uint8_t buf[sizeof(std::size_t) * 8];
    const microsal::memory_pool_config       cfg{buf, sizeof(buf), sizeof(std::size_t), 8, "cfg_test"};
    microsal::memory_pool                    pool{cfg};
    CHECK(pool.valid());
}

TEST_CASE("memory_pool: rejects overflowed backing-storage geometry")
{
    if constexpr (microsal::active_capabilities::has_native_memory_pool)
    {
        return;
    }

    alignas(std::size_t) std::uint8_t             storage[sizeof(std::size_t)]{};
    microsal::active_traits::memory_pool_handle_t handle{};
    const auto                                    result = osal_memory_pool_create(&handle, storage, sizeof(storage),
                                                                                   std::numeric_limits<std::size_t>::max(), 2U, nullptr);
    CHECK(result.code() == microsal::error_code::invalid_argument);
}

// ---------------------------------------------------------------------------
// block_size() accessor
// ---------------------------------------------------------------------------

TEST_CASE("memory_pool: block_size returns configured size")
{
    alignas(64) static std::uint8_t buf[64 * 4];
    microsal::memory_pool           pool{buf, sizeof(buf), 64, 4};
    REQUIRE(pool.valid());
    CHECK(pool.block_size() == 64U);
}

// ---------------------------------------------------------------------------
// available() initial count
// ---------------------------------------------------------------------------

TEST_CASE("memory_pool: available equals block_count at start")
{
    alignas(32) static std::uint8_t buf[32 * 4];
    microsal::memory_pool           pool{buf, sizeof(buf), 32, 4};
    REQUIRE(pool.valid());
    CHECK(pool.available() == 4U);
}

// ---------------------------------------------------------------------------
// allocate() basic
// ---------------------------------------------------------------------------

TEST_CASE("memory_pool: allocate returns non-null and decrements available")
{
    alignas(32) static std::uint8_t buf[32 * 4];
    microsal::memory_pool           pool{buf, sizeof(buf), 32, 4};
    REQUIRE(pool.valid());

    void* blk = pool.allocate();
    CHECK(blk != nullptr);
    CHECK(pool.available() == 3U);

    REQUIRE(pool.deallocate(blk).ok());
    CHECK(pool.available() == 4U);
}

#if defined(__cpp_lib_expected) && __cpp_lib_expected >= 202202L
TEST_CASE("memory_pool: allocate_expected returns expected void*")
{
    alignas(32) static std::uint8_t buf[32 * 2];
    microsal::memory_pool           pool{buf, sizeof(buf), 32, 2};
    REQUIRE(pool.valid());

    auto exp_b1 = pool.allocate_expected();
    REQUIRE(exp_b1.has_value());
    CHECK(*exp_b1 != nullptr);

    auto exp_b2 = pool.allocate_expected();
    REQUIRE(exp_b2.has_value());
    CHECK(*exp_b2 != *exp_b1);
    CHECK(pool.available() == 0U);

    auto exp_fail = pool.allocate_expected();
    REQUIRE_FALSE(exp_fail.has_value());
    CHECK(exp_fail.error() == microsal::error_code::out_of_resources);

    REQUIRE(pool.deallocate(*exp_b1).ok());
    const auto recovered = pool.allocate_expected();
    REQUIRE(recovered.has_value());
    CHECK(*recovered == *exp_b1);
    REQUIRE(pool.deallocate(*recovered).ok());
    REQUIRE(pool.deallocate(*exp_b2).ok());
    CHECK(pool.available() == 2U);
}

TEST_CASE("memory_pool: allocate_expected distinguishes an invalid pool from exhaustion")
{
    if constexpr (microsal::active_capabilities::has_native_memory_pool)
    {
        return;
    }

    alignas(std::size_t) std::uint8_t storage[sizeof(std::size_t)]{};
    microsal::memory_pool             pool{storage, sizeof(storage), std::numeric_limits<std::size_t>::max(), 2U};
    REQUIRE_FALSE(pool.valid());

    const auto allocated = pool.allocate_expected();
    REQUIRE_FALSE(allocated.has_value());
    CHECK(allocated.error() == microsal::error_code::not_initialized);
}
#endif

// ---------------------------------------------------------------------------
// Exhaust the pool — allocate returns nullptr when empty
// ---------------------------------------------------------------------------

TEST_CASE("memory_pool: allocate returns nullptr when exhausted")
{
    alignas(32) static std::uint8_t buf[32 * 2];
    microsal::memory_pool           pool{buf, sizeof(buf), 32, 2};
    REQUIRE(pool.valid());

    void* b1 = pool.allocate();
    void* b2 = pool.allocate();
    REQUIRE(b1 != nullptr);
    REQUIRE(b2 != nullptr);
    CHECK(pool.available() == 0U);

    void* b3 = pool.allocate();
    CHECK(b3 == nullptr);

    (void)pool.deallocate(b1);
    (void)pool.deallocate(b2);
}

// ---------------------------------------------------------------------------
// All blocks are distinct and writable
// ---------------------------------------------------------------------------

TEST_CASE("memory_pool: all blocks are distinct and writable")
{
    constexpr std::size_t                   kCount     = 8U;
    constexpr std::size_t                   kBlockSize = 64U;
    alignas(kBlockSize) static std::uint8_t buf[kBlockSize * kCount];
    microsal::memory_pool                   pool{buf, sizeof(buf), kBlockSize, kCount};
    REQUIRE(pool.valid());

    void* blocks[kCount];
    for (std::size_t i = 0; i < kCount; ++i)
    {
        blocks[i] = pool.allocate();
        REQUIRE(blocks[i] != nullptr);
        // Write a sentinel byte pattern.
        std::memset(blocks[i], static_cast<int>(i + 1), kBlockSize);
    }

    // Verify blocks don't overlap by checking sentinel values intact.
    for (std::size_t i = 0; i < kCount; ++i)
    {
        const auto* p  = static_cast<const std::uint8_t*>(blocks[i]);
        bool        ok = true;
        for (std::size_t j = 0; j < kBlockSize; ++j)
        {
            if (p[j] != static_cast<std::uint8_t>(i + 1))
            {
                ok = false;
                break;
            }
        }
        CHECK(ok);
    }

    for (auto* block : blocks)
    {
        (void)pool.deallocate(block);
    }
    CHECK(pool.available() == kCount);
}

// ---------------------------------------------------------------------------
// allocate_for — returns block within timeout
// ---------------------------------------------------------------------------

TEST_CASE("memory_pool: allocate_for succeeds when block is available")
{
    alignas(32) static std::uint8_t buf[32];
    microsal::memory_pool           pool{buf, sizeof(buf), 32, 1};
    REQUIRE(pool.valid());

    void* blk = pool.allocate_for(microsal::milliseconds{100});
    CHECK(blk != nullptr);
    (void)pool.deallocate(blk);
}

// ---------------------------------------------------------------------------
// allocate_for — times out when pool is exhausted
// ---------------------------------------------------------------------------

TEST_CASE("memory_pool: allocate_for times out when pool is empty")
{
    alignas(32) static std::uint8_t buf[32];
    microsal::memory_pool           pool{buf, sizeof(buf), 32, 1};
    REQUIRE(pool.valid());

    void* b1 = pool.allocate();
    REQUIRE(b1 != nullptr);

    const auto t0      = microsal::monotonic_clock::now();
    void*      blk     = pool.allocate_for(microsal::milliseconds{40});
    const auto elapsed = std::chrono::duration_cast<microsal::milliseconds>(microsal::monotonic_clock::now() - t0);

    CHECK(blk == nullptr);
    CHECK(elapsed.count() >= 30);

    (void)pool.deallocate(b1);
}

// ---------------------------------------------------------------------------
// deallocate — reuse after free
// ---------------------------------------------------------------------------

TEST_CASE("memory_pool: freed block can be reallocated")
{
    alignas(32) static std::uint8_t buf[32];
    microsal::memory_pool           pool{buf, sizeof(buf), 32, 1};
    REQUIRE(pool.valid());

    void* b1 = pool.allocate();
    REQUIRE(b1 != nullptr);
    CHECK(pool.available() == 0U);

    (void)pool.deallocate(b1);
    CHECK(pool.available() == 1U);

    void* b2 = pool.allocate();
    CHECK(b2 != nullptr);
    CHECK(pool.available() == 0U);
    (void)pool.deallocate(b2);
}

// ---------------------------------------------------------------------------
// Cross-thread: producer frees, consumer gets block via allocate_for
// ---------------------------------------------------------------------------

TEST_CASE("memory_pool: allocate_for unblocks when block is freed by another thread")
{
    alignas(32) static std::uint8_t buf[32];
    static microsal::memory_pool    pool{buf, sizeof(buf), 32, 1};

    // Pre-allocate the only block.
    void* held = pool.allocate();
    REQUIRE(held != nullptr);

    struct ctx_t
    {
        void* block;
    };
    static ctx_t ctx{held};

    // Releaser thread — frees after 50 ms.
    auto releaser = [](void* arg)
    {
        auto* c = static_cast<ctx_t*>(arg);
        microsal::thread::sleep_for(microsal::milliseconds{50});
        (void)pool.deallocate(c->block);
    };

    alignas(16) static std::uint8_t stack[65536];
    microsal::thread                t;
    microsal::thread_config         cfg{};
    cfg.entry       = releaser;
    cfg.arg         = &ctx;
    cfg.stack       = stack;
    cfg.stack_bytes = sizeof(stack);
    cfg.name        = "releaser";
    REQUIRE(t.create(cfg).ok());

    void* blk = pool.allocate_for(microsal::milliseconds{500});
    CHECK(blk != nullptr);

    REQUIRE(t.join().ok());
    if (blk != nullptr)
    {
        (void)pool.deallocate(blk);
    }
}

TEST_CASE("memory_pool: free-word hint revisits earlier words and excludes padding")
{
    alignas(16) std::uint64_t storage[97]{};
    microsal::memory_pool     pool{storage, sizeof(storage), sizeof(storage[0]), 97U};
    REQUIRE(pool.valid());
    void* blocks[97]{};
    for (auto& block : blocks)
    {
        block = pool.allocate();
        REQUIRE(block != nullptr);
    }
    CHECK(pool.allocate() == nullptr);
    for (unsigned i : {96U, 63U, 32U, 0U})
    {
        REQUIRE(pool.deallocate(blocks[i]).ok());
    }
    CHECK(pool.available() == 4U);
    for (unsigned i : {0U, 32U, 63U, 96U})
    {
        CHECK(pool.allocate() == blocks[i]);
    }
    CHECK(pool.allocate() == nullptr);
    for (auto* block : blocks)
    {
        REQUIRE(pool.deallocate(block).ok());
    }
    CHECK(pool.available() == 97U);
}
