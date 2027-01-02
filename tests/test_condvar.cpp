// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file test_condvar.cpp
/// @brief Tests for microsal::condvar.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include <microsal/microsal.hpp>
#include <atomic>

// Stacks for helper threads.
alignas(16) static std::uint8_t t_stack[65536];
alignas(16) static std::uint8_t t_stack2[65536];

// Helper to create a thread_config quickly.
static microsal::thread_config make_cfg(void (*entry)(void*), void* arg, void* stack, std::size_t stack_sz,
                                        const char* name)
{
    microsal::thread_config cfg{};
    cfg.entry       = entry;
    cfg.arg         = arg;
    cfg.stack       = stack;
    cfg.stack_bytes = stack_sz;
    cfg.name        = name;
    return cfg;
}

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

TEST_CASE("condvar: construction succeeds")
{
    microsal::condvar cv;
    CHECK(cv.valid());
}

// ---------------------------------------------------------------------------
// notify_one wakes one waiter
// ---------------------------------------------------------------------------

TEST_CASE("condvar: notify_one wakes one waiting thread")
{
    static microsal::mutex   mtx;
    static microsal::condvar cv;
    REQUIRE(mtx.valid());
    REQUIRE(cv.valid());

    static bool data_ready = false;
    static bool consumed   = false;
    data_ready             = false;
    consumed               = false;

    // Consumer thread: wait for the flag.
    auto consumer = [](void*)
    {
        mtx.lock();
        cv.wait(mtx, [] { return data_ready; });
        consumed = true;
        mtx.unlock();
    };

    microsal::thread t;
    REQUIRE(t.create(make_cfg(consumer, nullptr, t_stack, sizeof(t_stack), "cv_cons")).ok());

    // Let consumer reach the wait.
    microsal::thread::sleep_for(microsal::milliseconds{30});

    // Produce.
    mtx.lock();
    data_ready = true;
    mtx.unlock();
    cv.notify_one();

    t.join();
    CHECK(consumed);
}

// ---------------------------------------------------------------------------
// notify_all wakes all waiters
// ---------------------------------------------------------------------------

TEST_CASE("condvar: notify_all wakes all waiting threads")
{
    static microsal::mutex   mtx;
    static microsal::condvar cv;
    REQUIRE(mtx.valid());
    REQUIRE(cv.valid());

    static bool             go = false;
    static std::atomic<int> woke_up{0};
    go = false;
    woke_up.store(0);

    auto waiter = [](void*)
    {
        mtx.lock();
        cv.wait(mtx, [] { return go; });
        woke_up.fetch_add(1);
        mtx.unlock();
    };

    microsal::thread t1;
    microsal::thread t2;
    REQUIRE(t1.create(make_cfg(waiter, nullptr, t_stack, sizeof(t_stack), "cv_w1")).ok());
    REQUIRE(t2.create(make_cfg(waiter, nullptr, t_stack2, sizeof(t_stack2), "cv_w2")).ok());

    microsal::thread::sleep_for(microsal::milliseconds{30});

    mtx.lock();
    go = true;
    mtx.unlock();
    cv.notify_all();

    t1.join();
    t2.join();
    CHECK(woke_up.load() == 2);
}

// ---------------------------------------------------------------------------
// wait_for returns false on timeout
// ---------------------------------------------------------------------------

TEST_CASE("condvar: wait_for times out")
{
    static microsal::mutex   mtx;
    static microsal::condvar cv;
    REQUIRE(mtx.valid());
    REQUIRE(cv.valid());

    mtx.lock();
    bool ok = cv.wait_for(mtx, microsal::milliseconds{20});
    mtx.unlock();

    CHECK_FALSE(ok);
}

// ---------------------------------------------------------------------------
// wait_for returns true when notified before timeout
// ---------------------------------------------------------------------------

TEST_CASE("condvar: wait_for succeeds on notify before timeout")
{
    static microsal::mutex   mtx;
    static microsal::condvar cv;
    REQUIRE(mtx.valid());
    REQUIRE(cv.valid());

    static std::atomic<bool> result_ok{false};
    result_ok.store(false);

    auto waiter_fn = [](void*)
    {
        mtx.lock();
        result_ok.store(cv.wait_for(mtx, microsal::milliseconds{2000}));
        mtx.unlock();
    };

    microsal::thread t;
    REQUIRE(t.create(make_cfg(waiter_fn, nullptr, t_stack, sizeof(t_stack), "cv_wf")).ok());

    microsal::thread::sleep_for(microsal::milliseconds{30});
    cv.notify_one();

    t.join();
    CHECK(result_ok.load());
}

TEST_CASE("condvar: repeated late notifications do not wake a later waiter")
{
    microsal::mutex   mtx;
    microsal::condvar cv;
    REQUIRE(mtx.valid());
    REQUIRE(cv.valid());

    const auto wait_once = [&]
    {
        microsal::mutex::lock_guard guard{mtx};
        return cv.wait_for(mtx, microsal::milliseconds{1});
    };

    // Guarantee a late notification even if the notifier wins every race below.
    REQUIRE_FALSE(wait_once());
    REQUIRE(cv.checked_notify_one().ok());
    CHECK_FALSE(wait_once());

    auto notifier = [](void* arg)
    {
        auto& target = *static_cast<microsal::condvar*>(arg);
        microsal::thread::sleep_for(microsal::milliseconds{1});
        for (int i = 0; i < 8; ++i)
        {
            target.notify_one();
        }
    };

    constexpr int kIterations = 128;
    for (int iter = 0; iter < kIterations; ++iter)
    {
        CAPTURE(iter);

        microsal::thread t;
        REQUIRE(t.create(make_cfg(notifier, &cv, t_stack, sizeof(t_stack), "cv_race")).ok());

        (void)wait_once();
        REQUIRE(t.join().ok());
        CHECK_FALSE(wait_once());
    }
}

// ---------------------------------------------------------------------------
// Multiple signal/wait cycles
// ---------------------------------------------------------------------------

TEST_CASE("condvar: multiple cycles")
{
    static microsal::mutex   mtx;
    static microsal::condvar cv;
    REQUIRE(mtx.valid());
    REQUIRE(cv.valid());

    static std::atomic<int> step{0};
    step.store(0);

    auto worker = [](void*)
    {
        for (int i = 0; i < 3; ++i)
        {
            mtx.lock();
            while (step.load() != i * 2 + 1)
            {
                cv.wait(mtx);
            }
            step.fetch_add(1);
            mtx.unlock();
            cv.notify_one();
        }
    };

    microsal::thread t;
    REQUIRE(t.create(make_cfg(worker, nullptr, t_stack, sizeof(t_stack), "cv_cyc")).ok());

    for (int i = 0; i < 3; ++i)
    {
        mtx.lock();
        step.store(i * 2 + 1);
        mtx.unlock();
        cv.notify_one();

        // Wait for worker to advance step.
        for (int j = 0; j < 200; ++j)
        {
            microsal::thread::sleep_for(microsal::milliseconds{5});
            if (step.load() == i * 2 + 2)
            {
                break;
            }
        }
        CHECK(step.load() == i * 2 + 2);
    }

    t.join();
}

// ---------------------------------------------------------------------------
// wait(mutex, predicate) — spurious-wakeup safe
// ---------------------------------------------------------------------------

TEST_CASE("condvar: wait with predicate blocks until predicate is true")
{
    static microsal::mutex   mtx;
    static microsal::condvar cv;
    REQUIRE(mtx.valid());
    REQUIRE(cv.valid());

    static bool ready = false;
    ready             = false;

    auto setter = [](void*)
    {
        microsal::thread::sleep_for(microsal::milliseconds{40});
        {
            microsal::mutex::lock_guard lg{mtx};
            ready = true;
        }
        cv.notify_one();
    };

    microsal::thread t;
    REQUIRE(t.create(make_cfg(setter, nullptr, t_stack, sizeof(t_stack), "pred_wait")).ok());

    {
        microsal::mutex::lock_guard lg{mtx};
        cv.wait(mtx, [] { return ready; });
    }
    CHECK(ready);

    t.join();
}

// ---------------------------------------------------------------------------
// wait_for(mutex, timeout, predicate) — times out when predicate stays false
// ---------------------------------------------------------------------------

TEST_CASE("condvar: wait_for with predicate times out when predicate stays false")
{
    static microsal::mutex   mtx;
    static microsal::condvar cv;
    REQUIRE(mtx.valid());
    REQUIRE(cv.valid());

    mtx.lock();
    bool ok = cv.wait_for(mtx, microsal::milliseconds{30}, [] { return false; });
    mtx.unlock();

    CHECK_FALSE(ok);
}

// ---------------------------------------------------------------------------
// wait_for(mutex, timeout, predicate) — succeeds when predicate becomes true
// ---------------------------------------------------------------------------

TEST_CASE("condvar: wait_for with predicate succeeds before timeout")
{
    static microsal::mutex   mtx;
    static microsal::condvar cv;
    REQUIRE(mtx.valid());
    REQUIRE(cv.valid());

    static bool flag = false;
    flag             = false;

    auto setter = [](void*)
    {
        microsal::thread::sleep_for(microsal::milliseconds{20});
        {
            microsal::mutex::lock_guard lg{mtx};
            flag = true;
        }
        cv.notify_one();
    };

    microsal::thread t;
    REQUIRE(t.create(make_cfg(setter, nullptr, t_stack, sizeof(t_stack), "pred_wf")).ok());

    bool ok = false;
    {
        mtx.lock();
        ok = cv.wait_for(mtx, microsal::milliseconds{2000}, [] { return flag; });
        mtx.unlock();
    }
    CHECK(ok);

    t.join();
}

// ---------------------------------------------------------------------------
// wait_until — times out at deadline
// ---------------------------------------------------------------------------

TEST_CASE("condvar: wait_until times out at deadline")
{
    static microsal::mutex   mtx;
    static microsal::condvar cv;
    REQUIRE(mtx.valid());
    REQUIRE(cv.valid());

    const auto deadline = microsal::monotonic_clock::now() + microsal::milliseconds{30};
    mtx.lock();
    bool ok = cv.wait_until(mtx, deadline);
    mtx.unlock();

    CHECK_FALSE(ok);
    CHECK(microsal::monotonic_clock::now() >= deadline);
}

// ---------------------------------------------------------------------------
// wait_until(mutex, deadline, predicate) — succeeds when pred becomes true
// ---------------------------------------------------------------------------

TEST_CASE("condvar: wait_until with predicate succeeds before deadline")
{
    static microsal::mutex   mtx;
    static microsal::condvar cv;
    REQUIRE(mtx.valid());
    REQUIRE(cv.valid());

    static bool ready2 = false;
    ready2             = false;

    auto setter = [](void*)
    {
        microsal::thread::sleep_for(microsal::milliseconds{20});
        {
            microsal::mutex::lock_guard lg{mtx};
            ready2 = true;
        }
        cv.notify_one();
    };

    microsal::thread t;
    REQUIRE(t.create(make_cfg(setter, nullptr, t_stack, sizeof(t_stack), "wuntil_pred")).ok());

    const auto deadline = microsal::monotonic_clock::now() + microsal::milliseconds{2000};
    bool       ok       = false;
    {
        mtx.lock();
        ok = cv.wait_until(mtx, deadline, [] { return ready2; });
        mtx.unlock();
    }
    CHECK(ok);

    t.join();
}
