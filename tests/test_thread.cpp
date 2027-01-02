// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file test_thread.cpp
/// @brief Tests for microsal::thread.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include <microsal/microsal.hpp>
#include <atomic>
#include <cstring>

static_assert(microsal::thread::is_supported == microsal::supports_requirement<microsal::support_requirement::thread>);
static_assert(!microsal::capabilities<microsal::backend_threadx>::has_native_memory_pool);
static_assert(!microsal::capabilities<microsal::backend_px5>::has_native_memory_pool);
static_assert(!microsal::capabilities<microsal::backend_micrium>::has_native_memory_pool);
static_assert(!microsal::capabilities<microsal::backend_embos>::has_native_memory_pool);
static_assert(!microsal::capabilities<microsal::backend_chibios>::has_native_memory_pool);
static_assert(!microsal::capabilities<microsal::backend_vxworks>::has_native_memory_pool);
static_assert(!microsal::capabilities<microsal::backend_vxworks>::has_native_work_queue);
static_assert(!microsal::capabilities<microsal::backend_zephyr>::has_system_clock);
static_assert(microsal::thread::supports_timed_join == microsal::active_capabilities::has_timed_join);
static_assert(microsal::thread::supports_affinity == microsal::active_capabilities::has_thread_affinity);
static_assert(microsal::thread::supports_dynamic_priority ==
              microsal::active_capabilities::has_dynamic_thread_priority);
static_assert(microsal::thread::supports_task_notification == microsal::active_capabilities::has_task_notification);
static_assert(microsal::thread::supports_suspend_resume == microsal::active_capabilities::has_thread_suspend_resume);
static_assert(microsal::thread::supports_stack_watermark ==
              microsal::supports_requirement<microsal::support_requirement::thread_stack_watermark>);
static_assert(microsal::thread::supports_execution_time ==
              microsal::supports_requirement<microsal::support_requirement::thread_execution_time>);
static_assert(microsal::thread::supports_cpu_load_stats ==
              microsal::supports_requirement<microsal::support_requirement::thread_cpu_load_stats>);
static_assert(microsal::thread::supports_current_cpu ==
              microsal::supports_requirement<microsal::support_requirement::current_cpu_query>);

TEST_CASE("thread: default construction is not valid")
{
    microsal::thread t;
    CHECK_FALSE(t.valid());
}

TEST_CASE("thread: create and join")
{
    std::atomic_bool executed{false};

    struct ctx_t
    {
        std::atomic_bool* flag;
    } ctx{&executed};

    auto entry = [](void* arg)
    {
        auto* c = static_cast<ctx_t*>(arg);
        c->flag->store(true, std::memory_order_release);
    };

    alignas(16) static std::uint8_t stack[65536];
    microsal::thread                t;
    microsal::thread_config         cfg{};
    cfg.entry       = entry;
    cfg.arg         = &ctx;
    cfg.stack       = stack;
    cfg.stack_bytes = sizeof(stack);
    cfg.name        = "basic";
    REQUIRE(t.create(cfg).ok());
    CHECK(t.valid());

    REQUIRE(t.join().ok());
    CHECK(executed.load(std::memory_order_acquire));
    CHECK_FALSE(t.valid());  // After join, handle is cleared.
}

TEST_CASE("thread: detach")
{
    microsal::semaphore done{microsal::semaphore_type::binary, 0U};
    REQUIRE(done.valid());

    struct ctx_t
    {
        microsal::semaphore* sem;
    } ctx{&done};

    auto entry = [](void* arg)
    {
        auto* c = static_cast<ctx_t*>(arg);
        microsal::thread::sleep_for(microsal::milliseconds{10});
        c->sem->give();
    };

    alignas(16) static std::uint8_t stack[65536];
    microsal::thread                t;
    microsal::thread_config         cfg{};
    cfg.entry       = entry;
    cfg.arg         = &ctx;
    cfg.stack       = stack;
    cfg.stack_bytes = sizeof(stack);
    cfg.name        = "detach";
    REQUIRE(t.create(cfg).ok());
    REQUIRE(t.detach().ok());
    CHECK_FALSE(t.valid());

    // Wait for the detached thread to finish.
    CHECK(done.take_for(microsal::milliseconds{2000}));
}

TEST_CASE("thread: yield does not crash")
{
    microsal::thread::yield();
    CHECK(true);
}

TEST_CASE("thread: sleep_for")
{
    const auto t1 = microsal::monotonic_clock::now();
    microsal::thread::sleep_for(microsal::milliseconds{30});
    const auto t2      = microsal::monotonic_clock::now();
    const auto elapsed = std::chrono::duration_cast<microsal::milliseconds>(t2 - t1);
    CHECK(elapsed.count() >= 20);
}

TEST_CASE("thread: set_priority")
{
    std::atomic_bool ran{false};
    struct ctx_t
    {
        std::atomic_bool* flag;
    } ctx{&ran};

    auto entry = [](void* arg)
    {
        auto* c = static_cast<ctx_t*>(arg);
        c->flag->store(true, std::memory_order_release);
    };

    alignas(16) static std::uint8_t stack[65536];
    microsal::thread                t;
    microsal::thread_config         cfg{};
    cfg.entry       = entry;
    cfg.arg         = &ctx;
    cfg.priority    = microsal::PRIORITY_NORMAL;
    cfg.stack       = stack;
    cfg.stack_bytes = sizeof(stack);
    cfg.name        = "prio";
    REQUIRE(t.create(cfg).ok());

    // set_priority should at least not crash.
    (void)t.set_priority(microsal::PRIORITY_NORMAL + 1);

    REQUIRE(t.join().ok());
    CHECK(ran.load(std::memory_order_acquire));
}

TEST_CASE("thread: suspend/resume")
{
    std::atomic_bool keep_running{true};

    struct ctx_t
    {
        std::atomic_bool* running;
    } ctx{&keep_running};

    auto entry = [](void* arg)
    {
        auto* c = static_cast<ctx_t*>(arg);
        while (c->running->load(std::memory_order_relaxed))
        {
            microsal::thread::yield();
        }
    };

    alignas(16) static std::uint8_t stack[65536];
    microsal::thread                t;
    microsal::thread_config         cfg{};
    cfg.entry       = entry;
    cfg.arg         = &ctx;
    cfg.stack       = stack;
    cfg.stack_bytes = sizeof(stack);
    cfg.name        = "suspend_resume";
    REQUIRE(t.create(cfg).ok());

    const microsal::result s = t.suspend();
    if constexpr (microsal::active_capabilities::has_thread_suspend_resume)
    {
        CHECK(s.ok());
        CHECK(t.resume().ok());
    }
    else
    {
        CHECK(s == microsal::error_code::not_supported);
    }

    keep_running.store(false, std::memory_order_relaxed);
    REQUIRE(t.join().ok());
}

TEST_CASE("thread: join_for with timed join")
{
    if constexpr (!microsal::active_capabilities::has_timed_join)
    {
        MESSAGE("Skipped — backend does not support timed join");
        return;
    }

    auto entry = [](void*) { microsal::thread::sleep_for(microsal::milliseconds{10}); };

    alignas(16) static std::uint8_t stack[65536];
    microsal::thread                t;
    microsal::thread_config         cfg{};
    cfg.entry       = entry;
    cfg.arg         = nullptr;
    cfg.stack       = stack;
    cfg.stack_bytes = sizeof(stack);
    cfg.name        = "timed_join";
    REQUIRE(t.create(cfg).ok());

    // Long timeout — should succeed.
    auto r = t.join_for(microsal::milliseconds{5000});
    CHECK(r.ok());
}

// ---------------------------------------------------------------------------
// sleep_until
// ---------------------------------------------------------------------------

TEST_CASE("thread: sleep_until wakes at/after deadline")
{
    const auto before   = microsal::monotonic_clock::now();
    const auto deadline = before + microsal::milliseconds{30};
    microsal::thread::sleep_until(deadline);
    const auto after = microsal::monotonic_clock::now();
    CHECK(after >= deadline);
}

TEST_CASE("thread: sleep_until in the past returns immediately")
{
    const auto past   = microsal::monotonic_clock::now() - microsal::milliseconds{100};
    const auto before = microsal::monotonic_clock::now();
    microsal::thread::sleep_until(past);
    const auto after = microsal::monotonic_clock::now();
    // Should not sleep at all — delta should be tiny (well under 50 ms).
    CHECK((after - before) < microsal::milliseconds{50});
}

// ---------------------------------------------------------------------------
// microsal::this_thread
// ---------------------------------------------------------------------------

TEST_CASE("this_thread: yield does not crash")
{
    microsal::this_thread::yield();
}

TEST_CASE("this_thread: sleep_for sleeps at least the requested duration")
{
    const auto before = microsal::monotonic_clock::now();
    microsal::this_thread::sleep_for(microsal::milliseconds{20});
    const auto after = microsal::monotonic_clock::now();
    CHECK((after - before) >= microsal::milliseconds{20});
}

TEST_CASE("this_thread: sleep_until wakes at/after deadline")
{
    const auto deadline = microsal::monotonic_clock::now() + microsal::milliseconds{20};
    microsal::this_thread::sleep_until(deadline);
    CHECK(microsal::monotonic_clock::now() >= deadline);
}

TEST_CASE("thread: id mirrors the running thread when supported")
{
    if constexpr (!microsal::thread_identity_query_capability<microsal::active_backend>::value)
    {
        CHECK(microsal::this_thread::get_id() == microsal::INVALID_THREAD_ID);
        return;
    }

    CHECK(microsal::this_thread::get_id() != microsal::INVALID_THREAD_ID);

    microsal::semaphore ready{microsal::semaphore_type::binary, 0U};
    microsal::semaphore release{microsal::semaphore_type::binary, 0U};
    REQUIRE(ready.valid());
    REQUIRE(release.valid());

    struct ctx_t
    {
        microsal::semaphore*   ready;
        microsal::semaphore*   release;
        microsal::thread_id_t* worker_id;
    };

    microsal::thread_id_t worker_id = microsal::INVALID_THREAD_ID;
    ctx_t                 ctx{&ready, &release, &worker_id};

    auto entry = [](void* arg)
    {
        auto* c       = static_cast<ctx_t*>(arg);
        *c->worker_id = microsal::this_thread::get_id();
        c->ready->give();
        (void)c->release->take_for(microsal::milliseconds{2000});
    };

    alignas(16) static std::uint8_t stack[65536];
    microsal::thread                t;
    microsal::thread_config         cfg{};
    cfg.entry       = entry;
    cfg.arg         = &ctx;
    cfg.stack       = stack;
    cfg.stack_bytes = sizeof(stack);
    cfg.name        = "thread_id";
    REQUIRE(t.create(cfg).ok());
    REQUIRE(ready.take_for(microsal::milliseconds{2000}));

    CHECK(t.id() != microsal::INVALID_THREAD_ID);
    CHECK(t.id() == worker_id);

    release.give();
    REQUIRE(t.join().ok());
    CHECK(t.id() == microsal::INVALID_THREAD_ID);
}

TEST_CASE("thread: priority query follows backend support")
{
    microsal::priority_t priority = microsal::PRIORITY_LOWEST;

    if constexpr (!microsal::thread_priority_query_capability<microsal::active_backend>::value)
    {
        CHECK(microsal::this_thread::get_priority(priority) == microsal::error_code::not_supported);
        return;
    }

    REQUIRE(microsal::this_thread::get_priority(priority).ok());
    CHECK(priority >= microsal::PRIORITY_LOWEST);
    CHECK(priority <= microsal::PRIORITY_HIGHEST);
}

TEST_CASE("thread: affinity query follows backend support")
{
    microsal::affinity_t affinity = microsal::AFFINITY_ANY;

    if constexpr (!microsal::thread_affinity_query_capability<microsal::active_backend>::value)
    {
        CHECK(microsal::this_thread::get_affinity(affinity) == microsal::error_code::not_supported);
        return;
    }

    CHECK(microsal::this_thread::get_affinity(affinity).ok());
}

TEST_CASE("thread: current cpu follows capability")
{
    std::uint32_t cpu = 0U;

    if constexpr (microsal::thread::supports_current_cpu)
    {
        CHECK(microsal::this_thread::get_cpu(cpu).ok());
    }
    else
    {
        CHECK(microsal::this_thread::get_cpu(cpu) == microsal::error_code::not_supported);
    }
}

TEST_CASE("thread: stack watermark follows capability")
{
    std::size_t unused = 0U;

    if constexpr (microsal::thread::supports_stack_watermark)
    {
        CHECK(microsal::this_thread::stack_low_watermark_bytes(unused).ok());
        CHECK(unused > 0U);
    }
    else
    {
        CHECK(microsal::this_thread::stack_low_watermark_bytes(unused) == microsal::error_code::not_supported);
    }
}

TEST_CASE("thread: current execution_time follows capability")
{
    microsal::microseconds before{0};

    if constexpr (!microsal::thread::supports_execution_time)
    {
        CHECK(microsal::this_thread::execution_time(before) == microsal::error_code::not_supported);
        return;
    }

    REQUIRE(microsal::this_thread::execution_time(before).ok());

    volatile std::uint64_t sink = 0U;
    for (std::uint64_t i = 0U; i < 4'000'000U; ++i)
    {
        sink += i;
    }
    CHECK(sink > 0U);

    microsal::microseconds after{0};
    REQUIRE(microsal::this_thread::execution_time(after).ok());
    CHECK(after >= before);
}

TEST_CASE("thread: target execution_time follows capability")
{
    if constexpr (!microsal::thread::supports_execution_time)
    {
        microsal::thread       t;
        microsal::microseconds exec{0};
        CHECK(t.execution_time(exec) == microsal::error_code::not_supported);
        return;
    }

    microsal::semaphore ready{microsal::semaphore_type::binary, 0U};
    REQUIRE(ready.valid());

    static std::atomic<bool> keep_running{true};
    keep_running.store(true);

    struct ctx_t
    {
        microsal::semaphore* ready;
        std::atomic<bool>*   keep_running;
    } ctx{&ready, &keep_running};

    auto entry = [](void* arg)
    {
        auto* c = static_cast<ctx_t*>(arg);
        c->ready->give();
        while (c->keep_running->load())
        {
            microsal::thread::yield();
        }
    };

    alignas(16) static std::uint8_t stack[65536];
    microsal::thread                t;
    microsal::thread_config         cfg{};
    cfg.entry       = entry;
    cfg.arg         = &ctx;
    cfg.stack       = stack;
    cfg.stack_bytes = sizeof(stack);
    cfg.name        = "exec_time";
    REQUIRE(t.create(cfg).ok());
    REQUIRE(ready.take_for(microsal::milliseconds{2000}));

    microsal::microseconds exec{0};
    CHECK(t.execution_time(exec).ok());
    CHECK(exec.count() >= 0);

    keep_running.store(false);
    REQUIRE(t.join().ok());
}

TEST_CASE("thread_local_data: set/get in current thread")
{
    microsal::thread_local_data tls;
    REQUIRE(tls.valid());

    int value = 42;
    CHECK(tls.get() == nullptr);
    REQUIRE(tls.set(&value).ok());
    CHECK(tls.get() == &value);
}

TEST_CASE("thread_local_data: values are isolated per thread")
{
    microsal::thread_local_data tls;
    REQUIRE(tls.valid());

    int main_value = 1;
    REQUIRE(tls.set(&main_value).ok());

    microsal::semaphore done{microsal::semaphore_type::binary, 0U};
    REQUIRE(done.valid());

    struct ctx_t
    {
        microsal::thread_local_data* tls;
        microsal::semaphore*         done;
        int                          worker_value;
        void*                        seen_before;
        void*                        seen_after;
    } ctx{&tls, &done, 2, nullptr, nullptr};

    auto entry = [](void* arg)
    {
        auto* c        = static_cast<ctx_t*>(arg);
        c->seen_before = c->tls->get();
        (void)c->tls->set(&c->worker_value);
        c->seen_after = c->tls->get();
        c->done->give();
    };

    alignas(16) static std::uint8_t stack[65536];
    microsal::thread                t;
    microsal::thread_config         cfg{};
    cfg.entry       = entry;
    cfg.arg         = &ctx;
    cfg.stack       = stack;
    cfg.stack_bytes = sizeof(stack);
    cfg.name        = "tls_worker";
    REQUIRE(t.create(cfg).ok());

    CHECK(done.take_for(microsal::milliseconds{2000}));
    REQUIRE(t.join().ok());

    CHECK(ctx.seen_before == nullptr);
    CHECK(ctx.seen_after == &ctx.worker_value);
    CHECK(tls.get() == &main_value);
}

// ---------------------------------------------------------------------------
// Task notification — capability-gated
// ---------------------------------------------------------------------------

TEST_CASE("thread: set_priority respects has_dynamic_thread_priority")
{
    if constexpr (!microsal::active_capabilities::has_dynamic_thread_priority)
    {
        microsal::thread t;
        // Can't create a valid thread without a running RTOS here, but
        // set_priority on a default-constructed thread must not crash.
        const microsal::result r = t.set_priority(microsal::PRIORITY_NORMAL);
        CHECK(r == microsal::error_code::not_supported);
    }
    // When has_dynamic_thread_priority == true the main set_priority test
    // already exercises the happy path.
}

TEST_CASE("thread: task notify returns not_supported on stub backends")
{
    if constexpr (!microsal::active_capabilities::has_task_notification)
    {
        // Default-constructed (invalid) thread — the impl must return
        // not_supported without crashing regardless of handle state.
        microsal::thread t;
        CHECK(t.notify() == microsal::error_code::not_supported);
        CHECK(t.notify_isr() == microsal::error_code::not_supported);
        CHECK(microsal::thread::wait_for_notification(microsal::milliseconds{1}) ==
              microsal::error_code::not_supported);
    }
}

TEST_CASE("thread: task notify round-trip (native backends)")
{
    if constexpr (microsal::active_capabilities::has_task_notification)
    {
        // Spin up a worker that waits for a notification, then verify that
        // the notifying side can send a value and the worker receives it.
        static std::atomic<std::uint32_t> received{0};
        static microsal::semaphore        ready{microsal::semaphore_type::binary, 0U};
        static microsal::semaphore        done{microsal::semaphore_type::binary, 0U};
        REQUIRE(ready.valid());
        REQUIRE(done.valid());

        struct ctx_t
        {
        };
        static ctx_t ctx{};

        auto worker = [](void*)
        {
            ready.give();  // signal that we are about to wait
            std::uint32_t val = 0U;
            microsal::thread::wait_for_notification(microsal::milliseconds{2000}, &val);
            received.store(val);
            done.give();
        };

        alignas(16) static std::uint8_t stack[65536];
        microsal::thread                t;
        microsal::thread_config         cfg{};
        cfg.entry       = worker;
        cfg.arg         = &ctx;
        cfg.stack       = stack;
        cfg.stack_bytes = sizeof(stack);
        cfg.name        = "notify_worker";
        REQUIRE(t.create(cfg).ok());

        CHECK(ready.take_for(microsal::milliseconds{2000}));
        CHECK(t.notify(0xDEADBEEFU).ok());
        CHECK(done.take_for(microsal::milliseconds{2000}));
        CHECK(received.load() == 0xDEADBEEFU);
        REQUIRE(t.join().ok());
    }
}
