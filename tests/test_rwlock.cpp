// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file test_rwlock.cpp
/// @brief Tests for microsal::rwlock (multiple-reader / single-writer lock).
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include <microsal/microsal.hpp>
#include <atomic>

// Shared thread stacks.
alignas(16) static std::uint8_t t_stack_a[65536];
alignas(16) static std::uint8_t t_stack_b[65536];
alignas(16) static std::uint8_t t_stack_c[65536];

static microsal::thread_config make_cfg(void (*entry)(void*), void* arg, void* stack, std::size_t sz, const char* name)
{
    microsal::thread_config cfg{};
    cfg.entry       = entry;
    cfg.arg         = arg;
    cfg.stack       = stack;
    cfg.stack_bytes = sz;
    cfg.name        = name;
    return cfg;
}

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

TEST_CASE("rwlock: construction succeeds")
{
    microsal::rwlock rw;
    CHECK(rw.valid());
}

// ---------------------------------------------------------------------------
// Basic read lock / unlock
// ---------------------------------------------------------------------------

TEST_CASE("rwlock: read_lock and read_unlock")
{
    microsal::rwlock rw;
    REQUIRE(rw.valid());
    CHECK(rw.read_lock().ok());
    CHECK(rw.read_unlock().ok());
}

// ---------------------------------------------------------------------------
// Basic write lock / unlock
// ---------------------------------------------------------------------------

TEST_CASE("rwlock: write_lock and write_unlock")
{
    microsal::rwlock rw;
    REQUIRE(rw.valid());
    CHECK(rw.write_lock().ok());
    CHECK(rw.write_unlock().ok());
}

// ---------------------------------------------------------------------------
// Multiple concurrent readers
// ---------------------------------------------------------------------------

TEST_CASE("rwlock: multiple readers can hold lock concurrently")
{
    static microsal::rwlock  rw;
    static std::atomic<int>  inside{0};
    static std::atomic<int>  max_concurrent{0};
    static std::atomic<bool> overlap_detected{false};
    inside.store(0);
    max_concurrent.store(0);
    overlap_detected.store(false);

    auto reader = [](void*)
    {
        (void)rw.read_lock();
        const int n   = inside.fetch_add(1) + 1;
        int       cur = max_concurrent.load();
        while (cur < n && !max_concurrent.compare_exchange_weak(cur, n))
        {
        }
        if (inside.load() > 1)
        {
            overlap_detected.store(true);
        }
        microsal::thread::sleep_for(microsal::milliseconds{30});
        inside.fetch_sub(1);
        (void)rw.read_unlock();
    };

    microsal::thread ta;
    microsal::thread tb;
    REQUIRE(ta.create(make_cfg(reader, nullptr, t_stack_a, sizeof(t_stack_a), "reader_a")).ok());
    REQUIRE(tb.create(make_cfg(reader, nullptr, t_stack_b, sizeof(t_stack_b), "reader_b")).ok());
    REQUIRE(ta.join().ok());
    REQUIRE(tb.join().ok());

    // Both readers should have been inside simultaneously.
    CHECK(overlap_detected.load());
}

// ---------------------------------------------------------------------------
// Writer excludes readers
// ---------------------------------------------------------------------------

TEST_CASE("rwlock: writer blocks readers")
{
    static microsal::rwlock rw;
    static bool             reader_saw_data = false;
    static int              shared_value    = 0;
    reader_saw_data                         = false;
    shared_value                            = 0;

    struct ctx_t
    {
        int*  value;
        bool* saw;
    };

    // Writer holds the lock, sets value, releases.
    auto writer = [](void* arg)
    {
        auto* c = static_cast<ctx_t*>(arg);
        (void)rw.write_lock();
        *c->value = 99;
        microsal::thread::sleep_for(microsal::milliseconds{50});
        (void)rw.write_unlock();
    };

    // Reader waits for write lock to be released then reads.
    auto reader = [](void* arg)
    {
        auto* c = static_cast<ctx_t*>(arg);
        // Let writer get in first.
        microsal::thread::sleep_for(microsal::milliseconds{10});
        (void)rw.read_lock();
        *c->saw = (*c->value == 99);
        (void)rw.read_unlock();
    };

    static ctx_t ctx{&shared_value, &reader_saw_data};

    microsal::thread tw;
    microsal::thread tr;
    REQUIRE(tw.create(make_cfg(writer, &ctx, t_stack_a, sizeof(t_stack_a), "writer")).ok());
    REQUIRE(tr.create(make_cfg(reader, &ctx, t_stack_b, sizeof(t_stack_b), "reader")).ok());
    REQUIRE(tw.join().ok());
    REQUIRE(tr.join().ok());

    CHECK(reader_saw_data);
}

// ---------------------------------------------------------------------------
// Timed read lock — succeeds on unlocked lock
// ---------------------------------------------------------------------------

TEST_CASE("rwlock: read_lock_for succeeds on unlocked lock")
{
    microsal::rwlock rw;
    REQUIRE(rw.valid());
    CHECK(rw.read_lock_for(microsal::milliseconds{100}).ok());
    CHECK(rw.read_unlock().ok());
}

// ---------------------------------------------------------------------------
// Timed write lock — succeeds on unlocked lock
// ---------------------------------------------------------------------------

TEST_CASE("rwlock: write_lock_for succeeds on unlocked lock")
{
    microsal::rwlock rw;
    REQUIRE(rw.valid());
    CHECK(rw.write_lock_for(microsal::milliseconds{100}).ok());
    CHECK(rw.write_unlock().ok());
}

// ---------------------------------------------------------------------------
// Timed write lock — times out when writer holds it
// ---------------------------------------------------------------------------

TEST_CASE("rwlock: write_lock_for times out when another writer holds it")
{
    static microsal::rwlock rw;
    static std::atomic_bool writer_locked{false};

    auto holder = [](void*)
    {
        (void)rw.write_lock();
        writer_locked.store(true, std::memory_order_release);
        microsal::thread::sleep_for(microsal::milliseconds{200});
        (void)rw.write_unlock();
    };

    microsal::thread th;
    REQUIRE(th.create(make_cfg(holder, nullptr, t_stack_a, sizeof(t_stack_a), "holder")).ok());

    while (!writer_locked.load(std::memory_order_acquire))
    {
        microsal::thread::yield();
    }

    const auto result = rw.write_lock_for(microsal::milliseconds{20});
    CHECK_FALSE(result.ok());

    REQUIRE(th.join().ok());
}

// ---------------------------------------------------------------------------
// RAII read_guard
// ---------------------------------------------------------------------------

TEST_CASE("rwlock: read_guard RAII acquires and releases")
{
    microsal::rwlock rw;
    REQUIRE(rw.valid());
    {
        microsal::rwlock::read_guard rg{rw};
        CHECK(rw.valid());  // Still alive inside the guard.
    }
    // After guard destruction, write should succeed (not deadlock).
    CHECK(rw.write_lock_for(microsal::milliseconds{100}).ok());
    (void)rw.write_unlock();
}

// ---------------------------------------------------------------------------
// RAII write_guard
// ---------------------------------------------------------------------------

TEST_CASE("rwlock: write_guard RAII acquires and releases")
{
    microsal::rwlock rw;
    REQUIRE(rw.valid());
    {
        microsal::rwlock::write_guard wg{rw};
        CHECK(rw.valid());
    }
    // After guard destruction, read should succeed.
    CHECK(rw.read_lock_for(microsal::milliseconds{100}).ok());
    (void)rw.read_unlock();
}

// ---------------------------------------------------------------------------
// Writer exclusivity — only one writer at a time
// ---------------------------------------------------------------------------

TEST_CASE("rwlock: writers are mutually exclusive")
{
    static microsal::rwlock  rw;
    static std::atomic<int>  writers_inside{0};
    static std::atomic<bool> exclusivity_violated{false};
    writers_inside.store(0);
    exclusivity_violated.store(false);

    auto writer = [](void*)
    {
        for (int i = 0; i < 10; ++i)
        {
            (void)rw.write_lock();
            const int n = writers_inside.fetch_add(1) + 1;
            if (n > 1)
            {
                exclusivity_violated.store(true);
            }
            microsal::thread::sleep_for(microsal::milliseconds{2});
            writers_inside.fetch_sub(1);
            (void)rw.write_unlock();
        }
    };

    microsal::thread ta;
    microsal::thread tb;
    REQUIRE(ta.create(make_cfg(writer, nullptr, t_stack_a, sizeof(t_stack_a), "writer_a")).ok());
    REQUIRE(tb.create(make_cfg(writer, nullptr, t_stack_b, sizeof(t_stack_b), "writer_b")).ok());
    REQUIRE(ta.join().ok());
    REQUIRE(tb.join().ok());

    CHECK_FALSE(exclusivity_violated.load());
}

#if defined(OSAL_BACKEND_LINUX) || defined(OSAL_BACKEND_POSIX)
#include <thread>
TEST_CASE("rwlock: contended polls and finite waits have distinct errors")
{
    microsal::rwlock lock;
    REQUIRE(lock.valid());
    REQUIRE(lock.write_lock().ok());
    microsal::result read_poll{}, write_poll{}, read_timed{}, write_timed{};
    std::thread      contender(
        [&]
        {
            read_poll   = lock.read_lock_for(microsal::milliseconds{0});
            write_poll  = lock.write_lock_for(microsal::milliseconds{0});
            read_timed  = lock.read_lock_for(microsal::milliseconds{5});
            write_timed = lock.write_lock_for(microsal::milliseconds{5});
        });
    contender.join();
    CHECK(lock.write_unlock().ok());
    CHECK(read_poll == microsal::error_code::would_block);
    CHECK(write_poll == microsal::error_code::would_block);
    CHECK(read_timed == microsal::error_code::timeout);
    CHECK(write_timed == microsal::error_code::timeout);
    REQUIRE(lock.read_lock_for(microsal::milliseconds{0}).ok());
    CHECK(lock.read_unlock().ok());
}
#endif
