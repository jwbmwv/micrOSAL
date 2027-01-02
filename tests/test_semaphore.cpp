// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file test_semaphore.cpp
/// @brief Tests for microsal::semaphore (binary and counting).
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include <microsal/microsal.hpp>

// ---------------------------------------------------------------------------
// Binary semaphore
// ---------------------------------------------------------------------------

TEST_CASE("binary semaphore: construction succeeds")
{
    microsal::semaphore s{microsal::semaphore_type::binary, 0U};
    CHECK(s.valid());
}

TEST_CASE("binary semaphore: give then take")
{
    microsal::semaphore s{microsal::semaphore_type::binary, 0U};
    REQUIRE(s.valid());
    s.give();
    CHECK(s.try_take());
}

TEST_CASE("binary semaphore: try_take fails when empty")
{
    microsal::semaphore s{microsal::semaphore_type::binary, 0U};
    REQUIRE(s.valid());
    CHECK_FALSE(s.try_take());
}

TEST_CASE("binary semaphore: initialized with count=1")
{
    microsal::semaphore s{microsal::semaphore_type::binary, 1U};
    REQUIRE(s.valid());
    CHECK(s.try_take());
    CHECK_FALSE(s.try_take());
}

#if defined(OSAL_BACKEND_BAREMETAL)
TEST_CASE("binary semaphore: try_give rejects a second token")
{
    microsal::semaphore s{microsal::semaphore_type::binary, 0U};
    REQUIRE(s.valid());

    CHECK(s.try_give());
    CHECK_FALSE(s.try_give());
    CHECK(s.try_take());
    CHECK_FALSE(s.try_take());
}
#endif

TEST_CASE("binary semaphore: take_for with timeout")
{
    microsal::semaphore s{microsal::semaphore_type::binary, 0U};
    REQUIRE(s.valid());
    // Should time out since no one gives.
    CHECK_FALSE(s.take_for(microsal::milliseconds{20}));
}

// ---------------------------------------------------------------------------
// Counting semaphore
// ---------------------------------------------------------------------------

TEST_CASE("counting semaphore: construction succeeds")
{
    microsal::semaphore s{microsal::semaphore_type::counting, 0U, 10U};
    CHECK(s.valid());
}

TEST_CASE("counting semaphore: give and take multiple")
{
    microsal::semaphore s{microsal::semaphore_type::counting, 0U, 5U};
    REQUIRE(s.valid());

    s.give();
    s.give();
    s.give();

    CHECK(s.try_take());
    CHECK(s.try_take());
    CHECK(s.try_take());
    CHECK_FALSE(s.try_take());
}

TEST_CASE("counting semaphore: initial count")
{
    microsal::semaphore s{microsal::semaphore_type::counting, 3U, 5U};
    REQUIRE(s.valid());

    CHECK(s.try_take());
    CHECK(s.try_take());
    CHECK(s.try_take());
    CHECK_FALSE(s.try_take());
}

// ---------------------------------------------------------------------------
// Cross-thread signalling
// ---------------------------------------------------------------------------

TEST_CASE("semaphore: thread signalling")
{
    microsal::semaphore s{microsal::semaphore_type::binary, 0U};
    REQUIRE(s.valid());

    struct ctx_t
    {
        microsal::semaphore* sem;
    } ctx{&s};

    auto entry = [](void* arg)
    {
        auto* c = static_cast<ctx_t*>(arg);
        microsal::thread::sleep_for(microsal::milliseconds{20});
        c->sem->give();
    };

    alignas(16) static std::uint8_t stack[65536];
    microsal::thread                t;
    microsal::thread_config         cfg{};
    cfg.entry       = entry;
    cfg.arg         = &ctx;
    cfg.stack       = stack;
    cfg.stack_bytes = sizeof(stack);
    cfg.name        = "sem_signal";
    REQUIRE(t.create(cfg).ok());

    // Should block until the child gives (timed to avoid hanging on failure).
    CHECK(s.take_for(microsal::milliseconds{2000}));
    REQUIRE(t.join().ok());
}

// ---------------------------------------------------------------------------
// Config-based construction (FLASH placement)
// ---------------------------------------------------------------------------

TEST_CASE("semaphore: config construction — binary")
{
    const microsal::semaphore_config cfg{microsal::semaphore_type::binary, 1U, 1U};
    microsal::semaphore              s{cfg};
    REQUIRE(s.valid());
    CHECK(s.try_take());
    CHECK_FALSE(s.try_take());
}

TEST_CASE("semaphore: config construction — counting")
{
    const microsal::semaphore_config cfg{microsal::semaphore_type::counting, 3U, 10U};
    microsal::semaphore              s{cfg};
    REQUIRE(s.valid());

    CHECK(s.try_take());
    CHECK(s.try_take());
    CHECK(s.try_take());
    CHECK_FALSE(s.try_take());
}

TEST_CASE("semaphore: constexpr config compiles")
{
    constexpr microsal::semaphore_config cfg{};
    microsal::semaphore                  s{cfg};
    CHECK(s.valid());
}
