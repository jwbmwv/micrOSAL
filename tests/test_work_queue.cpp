// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file test_work_queue.cpp
/// @brief Tests for microsal::work_queue.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include <microsal/microsal.hpp>
#include <atomic>

#if defined(OSAL_BACKEND_BAREMETAL) || defined(OSAL_BACKEND_CHIBIOS) || defined(OSAL_BACKEND_CMSIS_RTOS) || \
    defined(OSAL_BACKEND_CMSIS_RTOS2) || defined(OSAL_BACKEND_EMBOS) || defined(OSAL_BACKEND_FREERTOS) ||   \
    defined(OSAL_BACKEND_MICRIUM) || defined(OSAL_BACKEND_NUTTX) || defined(OSAL_BACKEND_PX5) ||            \
    defined(OSAL_BACKEND_QNX) || defined(OSAL_BACKEND_THREADX) || defined(OSAL_BACKEND_VXWORKS)
#define OSAL_TEST_SHARED_EMULATED_WORK_QUEUE 1
#else
#define OSAL_TEST_SHARED_EMULATED_WORK_QUEUE 0
#endif

// Stack for the work queue's internal worker thread.
alignas(16) static std::uint8_t wq_stack[65536];
alignas(16) static std::uint8_t wq_flush_stack1[65536];
alignas(16) static std::uint8_t wq_flush_stack2[65536];

static microsal::thread_config make_wq_cfg(void (*entry)(void*), void* arg, void* stack, std::size_t stack_sz,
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

TEST_CASE("work_queue: construction succeeds")
{
    microsal::work_queue wq{wq_stack, sizeof(wq_stack), 8, "test_wq"};
    CHECK(wq.valid());
}

TEST_CASE("work_queue: zero-depth construction fails")
{
    microsal::work_queue wq{wq_stack, sizeof(wq_stack), 0, "test_wq"};
    CHECK_FALSE(wq.valid());
}

// ---------------------------------------------------------------------------
// Submit & flush
// ---------------------------------------------------------------------------

TEST_CASE("work_queue: submit and flush single item")
{
    microsal::work_queue wq{wq_stack, sizeof(wq_stack), 8, "test_wq"};
    REQUIRE(wq.valid());

    static std::atomic<bool> executed{false};
    executed.store(false);

    auto cb = [](void*) { executed.store(true); };
    REQUIRE(wq.submit(cb).ok());
    REQUIRE(wq.flush(microsal::milliseconds{2000}).ok());

    CHECK(executed.load());
}

TEST_CASE("work_queue: submit multiple items in order")
{
    microsal::work_queue wq{wq_stack, sizeof(wq_stack), 16, "test_wq"};
    REQUIRE(wq.valid());

    static std::atomic<int> counter{0};
    static int              order[4] = {};
    counter.store(0);
    for (int& value : order)
    {
        value = 0;
    }

    auto cb = [](void*)
    {
        const int idx = counter.fetch_add(1);
        if (idx < 4)
        {
            order[idx] = idx + 1;
        }
    };

    for (int i = 0; i < 4; ++i)
    {
        REQUIRE(wq.submit(cb).ok());
    }
    REQUIRE(wq.flush(microsal::milliseconds{2000}).ok());

    CHECK(counter.load() == 4);
    CHECK(order[0] == 1);
    CHECK(order[1] == 2);
    CHECK(order[2] == 3);
    CHECK(order[3] == 4);
}

TEST_CASE("work_queue: concurrent flush callers wait for in-flight work")
{
    microsal::work_queue wq{wq_stack, sizeof(wq_stack), 8, "test_wq"};
    REQUIRE(wq.valid());

    static microsal::semaphore gate{microsal::semaphore_type::binary, 0U};
    REQUIRE(gate.valid());
    while (gate.try_take())
    {
    }

    static std::atomic<microsal::work_queue*> active_wq{nullptr};
    active_wq.store(&wq, std::memory_order_release);

    static std::atomic<int> flush1_code{-1};
    static std::atomic<int> flush2_code{-1};

    flush1_code.store(-1);
    flush2_code.store(-1);

    auto blocker   = [](void*) { gate.take_for(microsal::milliseconds{2000}); };
    auto flush1_fn = [](void*)
    {
        auto* queue = active_wq.load(std::memory_order_acquire);
        if (queue != nullptr)
        {
            flush1_code.store(static_cast<int>(queue->flush(microsal::milliseconds{2000}).code()));
        }
    };
    auto flush2_fn = [](void*)
    {
        auto* queue = active_wq.load(std::memory_order_acquire);
        if (queue != nullptr)
        {
            flush2_code.store(static_cast<int>(queue->flush(microsal::milliseconds{2000}).code()));
        }
    };

    REQUIRE(wq.submit(blocker).ok());
    microsal::thread::sleep_for(microsal::milliseconds{20});

    microsal::thread flush1_thread;
    REQUIRE(flush1_thread.create(make_wq_cfg(flush1_fn, nullptr, wq_flush_stack1, sizeof(wq_flush_stack1), "wq_flush1"))
                .ok());

    microsal::thread flush2_thread;
    REQUIRE(flush2_thread.create(make_wq_cfg(flush2_fn, nullptr, wq_flush_stack2, sizeof(wq_flush_stack2), "wq_flush2"))
                .ok());

    gate.give();

    REQUIRE(flush1_thread.join().ok());
    REQUIRE(flush2_thread.join().ok());
    active_wq.store(nullptr, std::memory_order_release);

    CHECK(flush1_code.load() == static_cast<int>(microsal::error_code::ok));
    CHECK(flush2_code.load() == static_cast<int>(microsal::error_code::ok));
}

TEST_CASE("work_queue: flush succeeds while queue is full")
{
#if !OSAL_TEST_SHARED_EMULATED_WORK_QUEUE && !defined(OSAL_BACKEND_LINUX) && !defined(OSAL_BACKEND_POSIX)
    MESSAGE("Skipped — backend uses a native work queue");
#else
    microsal::work_queue wq{wq_stack, sizeof(wq_stack), 4, "test_wq"};
    REQUIRE(wq.valid());

    static microsal::semaphore gate{microsal::semaphore_type::binary, 0U};
    REQUIRE(gate.valid());

    static std::atomic<int> exec_count{0};
    exec_count.store(0, std::memory_order_relaxed);

    auto blocker  = [](void*) { gate.take_for(microsal::milliseconds{2000}); };
    auto counter  = [](void*) { (void)exec_count.fetch_add(1, std::memory_order_relaxed); };
    auto releaser = [](void*)
    {
        microsal::thread::sleep_for(microsal::milliseconds{20});
        gate.give();
    };

    REQUIRE(wq.submit(blocker).ok());
    microsal::thread::sleep_for(microsal::milliseconds{20});
    for (int i = 0; i < 4; ++i)
    {
        REQUIRE(wq.submit(counter).ok());
    }

    alignas(16) static std::uint8_t release_stack[65536];
    microsal::thread                release_thread;
    REQUIRE(
        release_thread.create(make_wq_cfg(releaser, nullptr, release_stack, sizeof(release_stack), "wq_release")).ok());

    CHECK(wq.pending() == 4U);
    const auto flush_result = wq.flush(microsal::milliseconds{2000});
    CAPTURE(static_cast<int>(flush_result.code()));
    REQUIRE(flush_result.ok());
    REQUIRE(release_thread.join().ok());
    CHECK(exec_count.load(std::memory_order_relaxed) == 4);
    CHECK(wq.pending() == 0U);
#endif
}

// ---------------------------------------------------------------------------
// Callback argument
// ---------------------------------------------------------------------------

TEST_CASE("work_queue: callback receives arg")
{
    microsal::work_queue wq{wq_stack, sizeof(wq_stack), 8, "test_wq"};
    REQUIRE(wq.valid());

    static std::atomic<std::uint32_t> value{0U};
    value.store(0U);

    auto cb = [](void* arg) { static_cast<std::atomic<std::uint32_t>*>(arg)->store(0xBEEFU); };

    REQUIRE(wq.submit(cb, &value).ok());
    REQUIRE(wq.flush(microsal::milliseconds{2000}).ok());

    CHECK(value.load() == 0xBEEFU);
}

// ---------------------------------------------------------------------------
// Pending count
// ---------------------------------------------------------------------------

TEST_CASE("work_queue: pending count decreases after flush")
{
    microsal::work_queue wq{wq_stack, sizeof(wq_stack), 16, "test_wq"};
    REQUIRE(wq.valid());

    static microsal::semaphore gate{microsal::semaphore_type::binary, 0U};
    REQUIRE(gate.valid());

    // Submit a blocker that holds the worker thread, then submit more.
    auto blocker = [](void*) { gate.take_for(microsal::milliseconds{2000}); };
    auto noop    = [](void*) {};

    REQUIRE(wq.submit(blocker).ok());
    microsal::thread::sleep_for(microsal::milliseconds{20});  // Let worker pick up blocker.

    REQUIRE(wq.submit(noop).ok());
    REQUIRE(wq.submit(noop).ok());
    CHECK(wq.pending() >= 2);

    // Release the blocker.
    gate.give();
    REQUIRE(wq.flush(microsal::milliseconds{2000}).ok());
    CHECK(wq.pending() == 0);
}

// ---------------------------------------------------------------------------
// Cancel all
// ---------------------------------------------------------------------------

TEST_CASE("work_queue: cancel_all discards pending items")
{
    microsal::work_queue wq{wq_stack, sizeof(wq_stack), 16, "test_wq"};
    REQUIRE(wq.valid());

    static microsal::semaphore gate{microsal::semaphore_type::binary, 0U};
    REQUIRE(gate.valid());

    static std::atomic<int> exec_count{0};
    exec_count.store(0);

    auto blocker = [](void*) { gate.take_for(microsal::milliseconds{2000}); };
    auto counter = [](void*) { exec_count.fetch_add(1); };

    // Worker picks up blocker, then we enqueue items and cancel them.
    REQUIRE(wq.submit(blocker).ok());
    microsal::thread::sleep_for(microsal::milliseconds{20});

    for (int i = 0; i < 5; ++i)
    {
        REQUIRE(wq.submit(counter).ok());
    }
    REQUIRE(wq.cancel_all().ok());

    gate.give();
    REQUIRE(wq.flush(microsal::milliseconds{2000}).ok());

    // The 5 counter items should NOT have executed (they were cancelled).
    CHECK(exec_count.load() == 0);
}

TEST_CASE("work_queue: cancel_all cannot complete a flush while a callback is running")
{
#if !OSAL_TEST_SHARED_EMULATED_WORK_QUEUE && !defined(OSAL_BACKEND_LINUX) && !defined(OSAL_BACKEND_POSIX)
    MESSAGE("Skipped — backend uses a native work queue");
#else
    microsal::work_queue wq{wq_stack, sizeof(wq_stack), 8, "test_wq"};
    REQUIRE(wq.valid());

    static std::atomic<microsal::work_queue*> active_wq{nullptr};
    active_wq.store(&wq, std::memory_order_release);

    static microsal::semaphore gate{microsal::semaphore_type::binary, 0U};
    REQUIRE(gate.valid());
    while (gate.try_take())
    {
    }

    static std::atomic<int> flush_code{-1};
    static std::atomic<int> exec_count{0};
    flush_code.store(-1, std::memory_order_relaxed);
    exec_count.store(0, std::memory_order_relaxed);

    auto blocker = [](void*) { gate.take_for(microsal::milliseconds{2000}); };
    auto counter = [](void*) { (void)exec_count.fetch_add(1, std::memory_order_relaxed); };
    auto flusher = [](void*)
    {
        auto* queue = active_wq.load(std::memory_order_acquire);
        if (queue != nullptr)
        {
            flush_code.store(static_cast<int>(queue->flush(microsal::milliseconds{50}).code()),
                             std::memory_order_release);
        }
    };

    REQUIRE(wq.submit(blocker).ok());
    microsal::thread::sleep_for(microsal::milliseconds{20});
    REQUIRE(wq.submit(counter).ok());
    REQUIRE(wq.submit(counter).ok());

    alignas(16) static std::uint8_t flush_stack[65536];
    microsal::thread                flush_thread;
    REQUIRE(
        flush_thread.create(make_wq_cfg(flusher, nullptr, flush_stack, sizeof(flush_stack), "wq_timeout_flush")).ok());

    microsal::thread::sleep_for(microsal::milliseconds{10});
    REQUIRE(wq.cancel_all().ok());
    REQUIRE(flush_thread.join().ok());

    CHECK(flush_code.load(std::memory_order_acquire) == static_cast<int>(microsal::error_code::timeout));
    CHECK(exec_count.load(std::memory_order_relaxed) == 0);

    gate.give();
    REQUIRE(wq.flush(microsal::milliseconds{2000}).ok());
    active_wq.store(nullptr, std::memory_order_release);
#endif
}

// ---------------------------------------------------------------------------
// Overflow when queue is full
// ---------------------------------------------------------------------------

TEST_CASE("work_queue: submit returns overflow when full")
{
    microsal::work_queue wq{wq_stack, sizeof(wq_stack), 4, "test_wq"};
    REQUIRE(wq.valid());

    static microsal::semaphore gate{microsal::semaphore_type::binary, 0U};
    REQUIRE(gate.valid());

    auto blocker = [](void*) { gate.take_for(microsal::milliseconds{2000}); };
    auto noop    = [](void*) {};

    // Fill the queue: 1 in the worker (blocker) + depth items in the ring.
    REQUIRE(wq.submit(blocker).ok());
    microsal::thread::sleep_for(microsal::milliseconds{20});

    for (int i = 0; i < 4; ++i)
    {
        REQUIRE(wq.submit(noop).ok());
    }

    // Next submit should fail with overflow.
    auto r = wq.submit(noop);
    CHECK(r.code() == microsal::error_code::overflow);

    // Clean up: cancel pending items, then drain the in-flight blocker.
    (void)wq.cancel_all();
    gate.give();
    REQUIRE(wq.flush(microsal::milliseconds{2000}).ok());
}

// ---------------------------------------------------------------------------
// submit_from_isr (not supported on Linux/POSIX)
// ---------------------------------------------------------------------------

TEST_CASE("work_queue: submit_from_isr returns not_supported")
{
    // Linux and POSIX do not support ISR-safe submit.
    if constexpr (microsal::active_capabilities::has_native_work_queue)
    {
        MESSAGE("Skipped — backend has native work queue with ISR support");
        return;
    }

    microsal::work_queue wq{wq_stack, sizeof(wq_stack), 8, "test_wq"};
    REQUIRE(wq.valid());

    auto cb = [](void*) {};
    CHECK(wq.submit_from_isr(cb).code() == microsal::error_code::not_supported);
}

// ---------------------------------------------------------------------------
// Config-based construction (FLASH placement)
// ---------------------------------------------------------------------------

alignas(16) static std::uint8_t wq_cfg_stack[65536];

TEST_CASE("work_queue: config construction")
{
    const microsal::work_queue_config cfg{wq_cfg_stack, sizeof(wq_cfg_stack), 8, "cfg_wq"};
    microsal::work_queue              wq{cfg};
    CHECK(wq.valid());

    static std::atomic_bool exec{false};
    exec.store(false, std::memory_order_relaxed);
    auto cb = [](void*) { exec.store(true, std::memory_order_release); };
    REQUIRE(wq.submit(cb).ok());
    REQUIRE(wq.flush(microsal::milliseconds{2000}).ok());
    CHECK(exec.load(std::memory_order_acquire));
}

#if defined(OSAL_TEST_FLUSH_WAIT)
#include <pthread.h>
#include <thread>

namespace
{
thread_local std::atomic<bool>* flush_entered = nullptr;
}

extern "C" int fault_real_pthread_cond_timedwait(pthread_cond_t*, pthread_mutex_t*,
                                                 const timespec*) asm("__real_pthread_cond_timedwait");
extern "C" int fault_wrap_pthread_cond_timedwait(pthread_cond_t* cv, pthread_mutex_t* mutex,
                                                 const timespec* deadline) asm("__wrap_pthread_cond_timedwait");
extern "C" int fault_wrap_pthread_cond_timedwait(pthread_cond_t* cv, pthread_mutex_t* mutex, const timespec* deadline)
{
    // The queue mutex remains held until the native wait registers this caller.
    if (flush_entered != nullptr)
    {
        flush_entered->store(true);
    }
    return fault_real_pthread_cond_timedwait(cv, mutex, deadline);
}

TEST_CASE("work_queue: zero waits preserve capacity and cancellation cannot strand a flush")
{
    struct context
    {
        microsal::semaphore started{microsal::semaphore_type::binary, 0U};
        microsal::semaphore release{microsal::semaphore_type::binary, 0U};
        std::atomic<bool>   finished{false};
    } state;
    std::atomic<unsigned> calls{0};
    microsal::work_queue  queue{wq_stack, sizeof(wq_stack), 2, "poll"};
    REQUIRE(queue.valid());
    // The worker can briefly hold the queue mutex even when idle. Retry only
    // a busy mutex, never a snapshot that reported outstanding work.
    const auto poll = [&]()
    {
        const auto end    = std::chrono::steady_clock::now() + std::chrono::seconds{1};
        auto       result = queue.flush(microsal::milliseconds{0});
        while (result == microsal::error_code::would_block && std::chrono::steady_clock::now() < end)
        {
            std::this_thread::yield();
            result = queue.flush(microsal::milliseconds{0});
        }
        return result;
    };
    REQUIRE(poll().ok());
    const auto blocker = [](void* argument)
    {
        auto& ctx = *static_cast<context*>(argument);
        ctx.started.give();
        ctx.finished.store(ctx.release.take_for(microsal::milliseconds{3000}));
    };
    REQUIRE(queue.submit(blocker, &state).ok());
    REQUIRE(state.started.take_for(microsal::milliseconds{1000}));
    for (unsigned i = 0; i < 8; ++i)
    {
        CHECK(poll() == microsal::error_code::timeout);
    }
    CHECK(queue.pending() == 0U);
    const auto count = [](void* arg) { static_cast<std::atomic<unsigned>*>(arg)->fetch_add(1); };
    REQUIRE(queue.submit(count, &calls).ok());
    REQUIRE(queue.submit(count, &calls).ok());
    std::atomic<bool> registered{false};
    microsal::result  status{};
    bool              finished_at_return = false;
    std::thread       waiter(
        [&]
        {
            flush_entered      = &registered;
            status             = queue.flush(microsal::milliseconds{2000});
            flush_entered      = nullptr;
            finished_at_return = state.finished.load();
        });
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds{1};
    while (!registered.load() && std::chrono::steady_clock::now() < limit)
    {
        std::this_thread::yield();
    }
    CHECK(registered.load());
    CHECK(queue.cancel_all().ok());
    CHECK(queue.pending() == 0U);
    CHECK(poll() == microsal::error_code::timeout);
    state.release.give();
    waiter.join();
    CHECK(status.ok());
    CHECK(finished_at_return);
    CHECK(calls.load() == 0U);
    CHECK(poll().ok());
}
#endif

#ifdef OSAL_TEST_FLUSH_WAIT
static thread_local bool                 fail_join_once;
static thread_local microsal::semaphore* release_on_join;
extern "C" int                           fault_real_pthread_join(pthread_t, void**) asm("__real_pthread_join");
extern "C" int fault_wrap_pthread_join(pthread_t id, void** result) asm("__wrap_pthread_join");
extern "C" int fault_wrap_pthread_join(pthread_t id, void** result)
{
    if (release_on_join)
    {
        (void)release_on_join->checked_give();
        release_on_join = nullptr;
    }
    if (fail_join_once)
    {
        fail_join_once = false;
        return EINVAL;
    }
    return fault_real_pthread_join(id, result);
}

TEST_CASE("shutdown retains a stopped worker after a native join failure")
{
    microsal::work_queue queue{wq_stack, sizeof(wq_stack), 4, "retry"};
    REQUIRE(queue.valid());
    fail_join_once = true;
    CHECK_FALSE(queue.shutdown().ok());
    CHECK(queue.valid());
    CHECK_FALSE(queue.submit([](void*) {}).ok());
    CHECK(queue.shutdown().ok());
    CHECK_FALSE(queue.valid());
}
#endif

#ifdef OSAL_TEST_FLUSH_WAIT
TEST_CASE("timer close preserves ownership on watcher join failure")
{
    microsal::timer timer{[](void*) {}, nullptr, microsal::milliseconds{1000}};
    REQUIRE(timer.start().ok());
    fail_join_once = true;
    CHECK_FALSE(timer.close().ok());
    CHECK(timer.valid());
    CHECK(timer.close().ok());
    CHECK_FALSE(timer.valid());
}

TEST_CASE("worker cannot shut down or flush its own queue")
{
    microsal::work_queue queue{wq_stack, sizeof(wq_stack), 4, "self"};
    std::atomic<bool>    rejected{};
    struct context
    {
        microsal::work_queue& queue;
        std::atomic<bool>&    rejected;
    } ctx{queue, rejected};
    REQUIRE(queue
                .submit(
                    [](void* arg)
                    {
                        auto& self    = *static_cast<context*>(arg);
                        self.rejected = !self.queue.shutdown().ok() && !self.queue.flush().ok();
                    },
                    &ctx)
                .ok());
    REQUIRE(queue.flush().ok());
    CHECK(rejected.load());
    CHECK(queue.shutdown().ok());
}
#endif

#ifdef OSAL_TEST_FLUSH_WAIT
static bool fail_on_call(unsigned& remaining)
{
    if (remaining == 0U)
        return false;
    --remaining;
    return remaining == 0U;
}

static thread_local unsigned fail_init_at;
static thread_local unsigned fail_destroy_at;
extern "C" int fault_real_pthread_cond_init(pthread_cond_t*, const pthread_condattr_t*) asm("__real_pthread_cond_init");
extern "C" int fault_real_pthread_cond_destroy(pthread_cond_t*) asm("__real_pthread_cond_destroy");
extern "C" int fault_wrap_pthread_cond_init(pthread_cond_t*           cv,
                                            const pthread_condattr_t* attr) asm("__wrap_pthread_cond_init");
extern "C" int fault_wrap_pthread_cond_init(pthread_cond_t* cv, const pthread_condattr_t* attr)
{
    return fail_on_call(fail_init_at) ? ENOMEM : fault_real_pthread_cond_init(cv, attr);
}
extern "C" int fault_wrap_pthread_cond_destroy(pthread_cond_t* cv) asm("__wrap_pthread_cond_destroy");
extern "C" int fault_wrap_pthread_cond_destroy(pthread_cond_t* cv)
{
    return fail_on_call(fail_destroy_at) ? EBUSY : fault_real_pthread_cond_destroy(cv);
}

TEST_CASE("queue lifecycle: unwind partial creation and retry partial cleanup")
{
    for (unsigned stage : {1U, 2U})
    {
        fail_init_at = stage;
        microsal::queue<int, 4> failed;
        CHECK_FALSE(failed.valid());
        fail_init_at = stage;
        microsal::work_queue failed_worker{wq_stack, sizeof(wq_stack), 4, "fail"};
        CHECK_FALSE(failed_worker.valid());

        microsal::queue<int, 4> queue;
        REQUIRE(queue.valid());
        fail_destroy_at = stage;
        CHECK_FALSE(queue.close().ok());
        REQUIRE(queue.valid());
        REQUIRE(queue.close().ok());

        microsal::work_queue worker{wq_stack, sizeof(wq_stack), 4, "retry"};
        REQUIRE(worker.valid());
        fail_destroy_at = stage;
        CHECK_FALSE(worker.shutdown().ok());
        REQUIRE(worker.valid());
        REQUIRE(worker.shutdown().ok());
    }
}
#endif

#ifdef OSAL_TEST_FLUSH_WAIT
TEST_CASE("shutdown joins an active callback after pending work is cancelled")
{
    struct context
    {
        microsal::semaphore   started{microsal::semaphore_type::binary, 0U};
        microsal::semaphore   release{microsal::semaphore_type::binary, 0U};
        std::atomic<unsigned> completed{};
    } ctx;
    microsal::work_queue worker{wq_stack, sizeof(wq_stack), 4, "active"};
    REQUIRE(worker
                .submit(
                    [](void* arg)
                    {
                        auto& state = *static_cast<context*>(arg);
                        (void)state.started.checked_give();
                        if (state.release.checked_take(microsal::milliseconds{2000}).ok())
                        {
                            ++state.completed;
                        }
                    },
                    &ctx)
                .ok());
    REQUIRE(ctx.started.checked_take(microsal::milliseconds{1000}).ok());
    REQUIRE(worker.submit([](void* arg) { *static_cast<std::atomic<unsigned>*>(arg) += 10U; }, &ctx.completed).ok());
    REQUIRE(worker.cancel_all().ok());
    release_on_join = &ctx.release;
    REQUIRE(worker.shutdown().ok());
    CHECK(ctx.completed.load() == 1U);
}
#endif
