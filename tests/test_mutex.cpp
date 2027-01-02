// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file test_mutex.cpp
/// @brief Tests for microsal::mutex (normal and recursive).
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include <microsal/microsal.hpp>
#include <atomic>

// ---------------------------------------------------------------------------
// Normal mutex
// ---------------------------------------------------------------------------

TEST_CASE("mutex: construction succeeds")
{
    microsal::mutex m;
    CHECK(m.valid());
}

TEST_CASE("mutex: lock and unlock")
{
    microsal::mutex m;
    REQUIRE(m.valid());
    m.lock();
    m.unlock();
}

TEST_CASE("mutex: try_lock succeeds on unlocked mutex")
{
    microsal::mutex m;
    REQUIRE(m.valid());
    CHECK(m.try_lock());
    m.unlock();
}

TEST_CASE("mutex: try_lock fails when already locked (from another thread)")
{
    microsal::mutex m;
    REQUIRE(m.valid());

    std::atomic_bool locked_by_child{false};
    std::atomic_bool child_done{false};

    struct ctx_t
    {
        microsal::mutex*  mtx;
        std::atomic_bool* locked;
        std::atomic_bool* done;
    } ctx{&m, &locked_by_child, &child_done};

    // Lock in a child thread, signal, then wait.
    auto entry = [](void* arg)
    {
        auto* c = static_cast<ctx_t*>(arg);
        c->mtx->lock();
        c->locked->store(true, std::memory_order_release);
        // Hold the lock for a bit.
        microsal::thread::sleep_for(microsal::milliseconds{100});
        c->mtx->unlock();
        c->done->store(true, std::memory_order_release);
    };

    alignas(16) static std::uint8_t stack[65536];
    microsal::thread                t;
    microsal::thread_config         cfg{};
    cfg.entry       = entry;
    cfg.arg         = &ctx;
    cfg.stack       = stack;
    cfg.stack_bytes = sizeof(stack);
    cfg.name        = "lock_test";
    REQUIRE(t.create(cfg).ok());

    // Wait for child to acquire.
    while (!locked_by_child.load(std::memory_order_acquire))
    {
        microsal::thread::yield();
    }

    // try_lock should fail since child holds it.
    CHECK_FALSE(m.try_lock());

    REQUIRE(t.join().ok());
    CHECK(child_done.load(std::memory_order_acquire));

    // Now it should be unlocked.
    CHECK(m.try_lock());
    m.unlock();
}

TEST_CASE("mutex: try_lock_for succeeds within timeout")
{
    microsal::mutex m;
    REQUIRE(m.valid());
    CHECK(m.try_lock_for(microsal::milliseconds{100}));
    m.unlock();
}

TEST_CASE("mutex: lock_guard RAII")
{
    microsal::mutex m;
    REQUIRE(m.valid());
    {
        microsal::mutex::lock_guard guard{m};
        // Mutex should be locked here — can't easily test from same thread,
        // but at minimum the guard constructors/destructors don't crash.
    }
    // After guard is destroyed, mutex should be unlocked.
    CHECK(m.try_lock());
    m.unlock();
}

// ---------------------------------------------------------------------------
// Recursive mutex
// ---------------------------------------------------------------------------

TEST_CASE("recursive mutex: construction succeeds")
{
    microsal::mutex m{microsal::mutex_type::recursive};
    CHECK(m.valid());
}

TEST_CASE("recursive mutex: double lock from same thread")
{
    if constexpr (!microsal::active_capabilities::has_recursive_mutex)
    {
        MESSAGE("Skipped — backend does not support recursive mutex");
        return;
    }

    microsal::mutex m{microsal::mutex_type::recursive};
    REQUIRE(m.valid());
    m.lock();
    // Second lock from same thread should not deadlock.
    CHECK(m.try_lock());
    m.unlock();
    m.unlock();
}

// ---------------------------------------------------------------------------
// Config-based construction (FLASH placement)
// ---------------------------------------------------------------------------

TEST_CASE("mutex: config construction — normal")
{
    const microsal::mutex_config cfg{microsal::mutex_type::normal};
    microsal::mutex              m{cfg};
    CHECK(m.valid());
    CHECK(m.try_lock());
    m.unlock();
}

TEST_CASE("mutex: config construction — recursive")
{
    if constexpr (!microsal::active_capabilities::has_recursive_mutex)
    {
        MESSAGE("Skipped — backend does not support recursive mutex");
        return;
    }

    const microsal::mutex_config cfg{microsal::mutex_type::recursive};
    microsal::mutex              m{cfg};
    REQUIRE(m.valid());
    m.lock();
    CHECK(m.try_lock());
    m.unlock();
    m.unlock();
}

TEST_CASE("mutex: constexpr config compiles")
{
    // Verify the config struct is constexpr-constructible (FLASH-eligible).
    constexpr microsal::mutex_config cfg{};
    microsal::mutex                  m{cfg};
    CHECK(m.valid());
}
