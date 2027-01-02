// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file tests/freertos/src/main.cpp
/// @brief MicrOSAL doctest suite for the FreeRTOS backend.
///
/// Runs all OSAL primitive tests on top of the FreeRTOS-Kernel v11 POSIX
/// simulation port.  The POSIX port runs on Linux as a normal process using
/// POSIX signals to simulate preemption; no cross-compiler or emulator is
/// required.
///
/// Entry flow
/// ──────────
/// 1. main() creates a single high-priority "runner" task and calls
///    vTaskStartScheduler() which blocks until vTaskEndScheduler() is called.
/// 2. The runner task executes the doctest context, stores the exit code in a
///    global, and calls vTaskEndScheduler().
/// 3. main() returns the stored exit code to CTest.
///
/// Build:
///   cmake -B build-freertos tests/freertos -DCMAKE_BUILD_TYPE=Debug
///   cmake --build build-freertos -j$(nproc)
///   ctest --test-dir build-freertos --output-on-failure

#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest/doctest.h>

#include "../../../src/freertos/tick_count.hpp"
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"
#include "timers.h"

#include <microsal/irq_mask_guard.hpp>
#include <microsal/microsal.hpp>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <atomic>

#if defined(OSAL_FREERTOS_POSIX_CANCEL_CLEANUP)
#include <pthread.h>

namespace
{
void unlock_cancelled_wait(void* mutex) noexcept
{
    (void)pthread_mutex_unlock(static_cast<pthread_mutex_t*>(mutex));
}
}  // namespace

// GNU ld's --wrap interface requires these reserved symbol names.
// NOLINTBEGIN(bugprone-reserved-identifier)
extern "C" int __real_pthread_cond_wait(pthread_cond_t*, pthread_mutex_t*);
extern "C" int __real_pthread_cond_timedwait(pthread_cond_t*, pthread_mutex_t*, const timespec*);

// The POSIX simulator's event wait must release its reacquired mutex when
// vPortCancelThread cancels it. Link only hosted tests with --wrap for these APIs.
extern "C" int __wrap_pthread_cond_wait(pthread_cond_t* condition, pthread_mutex_t* mutex)
{
    int rc = 0;
    pthread_cleanup_push(unlock_cancelled_wait, mutex);
    rc = __real_pthread_cond_wait(condition, mutex);
    pthread_cleanup_pop(0);
    return rc;
}

extern "C" int __wrap_pthread_cond_timedwait(pthread_cond_t* condition, pthread_mutex_t* mutex,
                                             const timespec* deadline)
{
    int rc = 0;
    pthread_cleanup_push(unlock_cancelled_wait, mutex);
    rc = __real_pthread_cond_timedwait(condition, mutex, deadline);
    pthread_cleanup_pop(0);
    return rc;
}
// NOLINTEND(bugprone-reserved-identifier)
#endif

// ---------------------------------------------------------------------------
// Static memory for the idle task and timer task (required when
// configSUPPORT_STATIC_ALLOCATION == 1)
// ---------------------------------------------------------------------------
static StaticTask_t s_idle_tcb;
static StackType_t  s_idle_stack[configMINIMAL_STACK_SIZE];
static StaticTask_t s_timer_tcb;
static StackType_t  s_timer_stack[configTIMER_TASK_STACK_DEPTH];

extern "C" void vApplicationGetIdleTaskMemory(StaticTask_t** ppxIdleTaskTCBBuffer, StackType_t** ppxIdleTaskStackBuffer,
                                              configSTACK_DEPTH_TYPE* pulIdleTaskStackSize)
{
    *ppxIdleTaskTCBBuffer   = &s_idle_tcb;
    *ppxIdleTaskStackBuffer = s_idle_stack;
    *pulIdleTaskStackSize   = configMINIMAL_STACK_SIZE;
}

extern "C" void vApplicationGetTimerTaskMemory(StaticTask_t**          ppxTimerTaskTCBBuffer,
                                               StackType_t**           ppxTimerTaskStackBuffer,
                                               configSTACK_DEPTH_TYPE* pulTimerTaskStackSize)
{
    *ppxTimerTaskTCBBuffer   = &s_timer_tcb;
    *ppxTimerTaskStackBuffer = s_timer_stack;
    *pulTimerTaskStackSize   = configTIMER_TASK_STACK_DEPTH;
}

// Minimal stack-overflow hook (required if configCHECK_FOR_STACK_OVERFLOW > 0)
extern "C" void vApplicationStackOverflowHook(TaskHandle_t, char* pcTaskName)
{
    (void)pcTaskName;
    std::abort();
}

// ---------------------------------------------------------------------------
// Doctest runner task
// ---------------------------------------------------------------------------
static int    g_exit_code = 0;
static int    g_argc      = 0;
static char** g_argv      = nullptr;

static void runner_task(void* /*pvParam*/)
{
    doctest::Context ctx;
    (void)ctx.applyCommandLine(g_argc, g_argv);
    ctx.setOption("no-breaks", true);  // don't break into debugger on failure
    g_exit_code = ctx.run();
    vTaskEndScheduler();
    vTaskDelete(nullptr);
}

// ---------------------------------------------------------------------------
// main
// ---------------------------------------------------------------------------
int main(int argc, char** argv)
{
    // The runner executes inside a FreeRTOS task, so retain the process
    // arguments until doctest receives them there.
    g_argc = argc;
    g_argv = argv;

    xTaskCreate(runner_task, "doctest_runner", static_cast<configSTACK_DEPTH_TYPE>(131072 / sizeof(StackType_t)),
                nullptr, configMAX_PRIORITIES - 2, nullptr);

    vTaskStartScheduler();  // returns after vTaskEndScheduler()
    return g_exit_code;
}

// ==========================================================================
//  Test cases — mirror of the Linux/POSIX doctest suite
// ==========================================================================

static_assert(microsal::irq_mask_guard::is_supported);

// --------------------------------------------------------------------------
// microsal::irq_mask_guard
// --------------------------------------------------------------------------

TEST_CASE("freertos/irq_mask_guard: construction")
{
    microsal::irq_mask_guard guard;
    CHECK(guard.active());
}

TEST_CASE("freertos/irq_mask_guard: nested scopes are safe")
{
    microsal::irq_mask_guard outer;
    CHECK(outer.active());

    {
        microsal::irq_mask_guard inner;
        CHECK(inner.active());
        CHECK(outer.active());
    }

    CHECK(outer.active());
}

// --------------------------------------------------------------------------
// Clock
// --------------------------------------------------------------------------

TEST_CASE("freertos/clock: 16-bit ticks and an 8-bit overflow counter extend across combined wraps")
{
    const auto sample = [](std::uint16_t tick, std::int8_t wraps, std::uint64_t previous)
    { return microsal::detail::freertos_ticks(tick, wraps, previous); };
    auto now = sample(0xFFFFU, 127, 0U);
    CHECK(now == 0x7FFFFFU);
    now = sample(0U, -128, now);
    CHECK(now == 0x800000U);
    now = sample(0xFFFFU, -1, now);
    CHECK(now == 0xFFFFFFU);
    now = sample(0U, 0, now);
    CHECK(now == 0x1000000U);
    CHECK(sample(0U, 0, now) == now);
    now = sample(0xFFFEU, -1, now);
    CHECK(sample(1U, 0, now) == 0x2000001U);
}

TEST_CASE("freertos/clock: monotonic time continues across the kernel tick wrap")
{
    // FreeRTOSConfig.h starts the kernel just below 2^32 ticks; 32-bit TickType_t ports wrap there.
    constexpr std::int64_t wrap_ms =
        ((static_cast<std::int64_t>(UINT32_MAX) + 1) * 1000LL) / static_cast<std::int64_t>(configTICK_RATE_HZ);

    std::int64_t previous = osal_clock_monotonic_ms();
    for (int i = 0; (i < 400) && (previous < wrap_ms); ++i)
    {
        vTaskDelay(pdMS_TO_TICKS(5));
        const std::int64_t now = osal_clock_monotonic_ms();
        CHECK(now >= previous);
        previous = now;
    }
    REQUIRE(previous >= wrap_ms);
    if constexpr (sizeof(TickType_t) == sizeof(std::uint32_t))
    {
        CHECK(xTaskGetTickCount() < static_cast<TickType_t>(configINITIAL_TICK_COUNT));
    }
    CHECK(microsal::monotonic_clock::now().time_since_epoch().count() >= wrap_ms);

    const microsal::tick_t ticks = osal_clock_ticks();
    CHECK(static_cast<microsal::tick_t>(static_cast<microsal::tick_t>(xTaskGetTickCount()) - ticks) <= 1U);
}

// --------------------------------------------------------------------------
// microsal::mutex
// --------------------------------------------------------------------------

TEST_CASE("freertos/mutex: construction succeeds")
{
    microsal::mutex m;
    CHECK(m.valid());
}

TEST_CASE("freertos/mutex: lock and unlock")
{
    microsal::mutex m;
    REQUIRE(m.valid());
    m.lock();
    m.unlock();
}

TEST_CASE("freertos/mutex: try_lock succeeds when free")
{
    microsal::mutex m;
    REQUIRE(m.valid());
    CHECK(m.try_lock());
    m.unlock();
}

TEST_CASE("freertos/mutex: recursive depth and normal non-recursion")
{
    microsal::mutex normal;
    REQUIRE(normal.valid());
    REQUIRE(normal.try_lock());
    CHECK_FALSE(normal.try_lock());
    normal.unlock();

    microsal::mutex recursive{microsal::mutex_type::recursive};
    REQUIRE(recursive.valid());
    REQUIRE(recursive.try_lock());
    REQUIRE(recursive.try_lock_for(microsal::milliseconds{0}));
    recursive.unlock();

    struct context
    {
        microsal::mutex* mutex;
        bool             acquired{false};
    } ctx{&recursive};
    alignas(16) static std::uint8_t stack[65536];
    microsal::thread_config         cfg{};
    cfg.entry = [](void* arg)
    {
        auto* c     = static_cast<context*>(arg);
        c->acquired = c->mutex->try_lock();
        if (c->acquired)
            c->mutex->unlock();
    };
    cfg.arg         = &ctx;
    cfg.stack       = stack;
    cfg.stack_bytes = sizeof(stack);
    microsal::thread probe;
    REQUIRE(probe.create(cfg).ok());
    REQUIRE(probe.join().ok());
    CHECK_FALSE(ctx.acquired);
    recursive.unlock();
    REQUIRE(recursive.try_lock());
    recursive.unlock();
}

TEST_CASE("freertos/mutex: try_lock fails when held by another thread")
{
    microsal::mutex m;
    REQUIRE(m.valid());

    struct ctx_t
    {
        microsal::mutex* mtx;
        bool             could_lock{false};
    };
    static ctx_t ctx{&m};
    ctx.could_lock = false;

    m.lock();  // hold from current task

    constexpr std::size_t           kStack = 65536U;
    alignas(16) static std::uint8_t stack[kStack];
    microsal::thread_config         cfg{};
    cfg.entry = [](void* arg)
    {
        auto* c       = static_cast<ctx_t*>(arg);
        c->could_lock = c->mtx->try_lock();
        if (c->could_lock)
            c->mtx->unlock();
    };
    cfg.arg         = &ctx;
    cfg.priority    = microsal::PRIORITY_NORMAL;
    cfg.stack       = stack;
    cfg.stack_bytes = kStack;
    cfg.name        = "mtx_probe";

    microsal::thread t;
    REQUIRE(t.create(cfg).ok());
    (void)t.join();

    CHECK_FALSE(ctx.could_lock);
    m.unlock();
}

TEST_CASE("freertos/mutex: timed lock times out")
{
    if constexpr (!microsal::active_capabilities::has_timed_mutex)
    {
        MESSAGE("Skipped — backend lacks timed mutex");
        return;
    }
    microsal::mutex m;
    REQUIRE(m.valid());
    m.lock();

    struct ctx_t
    {
        microsal::mutex* mtx;
        bool             timed_out{false};
    };
    static ctx_t ctx{&m};

    constexpr std::size_t           kStack = 65536U;
    alignas(16) static std::uint8_t stack[kStack];
    microsal::thread_config         cfg{};
    cfg.entry = [](void* arg)
    {
        auto* c      = static_cast<ctx_t*>(arg);
        c->timed_out = !c->mtx->try_lock_for(microsal::milliseconds{50});
    };
    cfg.arg         = &ctx;
    cfg.priority    = microsal::PRIORITY_NORMAL;
    cfg.stack       = stack;
    cfg.stack_bytes = kStack;
    cfg.name        = "mtx_timeout";

    microsal::thread t;
    REQUIRE(t.create(cfg).ok());
    (void)t.join();

    CHECK(ctx.timed_out);
    m.unlock();
}

TEST_CASE("freertos/mutex: lock_guard RAII")
{
    microsal::mutex m;
    REQUIRE(m.valid());
    {
        microsal::mutex::lock_guard g{m};
        (void)g;
    }
    CHECK(m.try_lock());
    m.unlock();
}

// --------------------------------------------------------------------------
// microsal::semaphore
// --------------------------------------------------------------------------

#if defined(OSAL_FREERTOS_POSIX_CANCEL_CLEANUP)
TEST_CASE("freertos/posix: cancelled condition waits release the event mutex")
{
    for (const bool timed : {false, true})
    {
        pthread_mutex_t mutex     = PTHREAD_MUTEX_INITIALIZER;
        pthread_cond_t  condition = PTHREAD_COND_INITIALIZER;
        struct context
        {
            pthread_mutex_t*  mutex;
            pthread_cond_t*   condition;
            std::atomic<bool> entered{false};
            bool              timed;
        } ctx{&mutex, &condition, false, timed};
        pthread_t worker{};
        REQUIRE(pthread_create(
                    &worker, nullptr,
                    +[](void* arg) -> void*
                    {
                        auto* c = static_cast<context*>(arg);
                        (void)pthread_mutex_lock(c->mutex);
                        c->entered.store(true);
                        for (;;)
                        {
                            if (c->timed)
                            {
                                timespec deadline{};
                                (void)clock_gettime(CLOCK_REALTIME, &deadline);
                                deadline.tv_sec += 10;
                                (void)pthread_cond_timedwait(c->condition, c->mutex, &deadline);
                            }
                            else
                            {
                                (void)pthread_cond_wait(c->condition, c->mutex);
                            }
                        }
                    },
                    &ctx) == 0);
        while (!ctx.entered.load())
            microsal::thread::sleep_for(microsal::milliseconds{1});
        REQUIRE(pthread_mutex_lock(&mutex) == 0);
        REQUIRE(pthread_mutex_unlock(&mutex) == 0);
        REQUIRE(pthread_cancel(worker) == 0);
        void* result = nullptr;
        REQUIRE(pthread_join(worker, &result) == 0);
        CHECK(result == PTHREAD_CANCELED);
        REQUIRE(pthread_mutex_trylock(&mutex) == 0);
        REQUIRE(pthread_mutex_unlock(&mutex) == 0);
        REQUIRE(pthread_cond_destroy(&condition) == 0);
        REQUIRE(pthread_mutex_destroy(&mutex) == 0);
    }
}
#endif

TEST_CASE("freertos/semaphore: binary give/take")
{
    microsal::semaphore s{microsal::semaphore_type::binary, 0U};
    REQUIRE(s.valid());
    s.give();
    CHECK(s.try_take());
    CHECK_FALSE(s.try_take());
}

TEST_CASE("freertos/semaphore: counting semaphore")
{
    microsal::semaphore s{microsal::semaphore_type::counting, 0U, 10U};
    REQUIRE(s.valid());
    s.give();
    s.give();
    s.give();
    CHECK(s.try_take());
    CHECK(s.try_take());
    CHECK(s.try_take());
    CHECK_FALSE(s.try_take());
}

TEST_CASE("freertos/semaphore: take_for timeout")
{
    microsal::semaphore s{microsal::semaphore_type::binary, 0U};
    REQUIRE(s.valid());
    CHECK_FALSE(s.take_for(microsal::milliseconds{30}));
}

TEST_CASE("freertos/semaphore: bounded counts reject overflow")
{
    for (const unsigned ceiling : {1U, 3U})
    {
        microsal::active_traits::semaphore_handle_t handle{};
        REQUIRE(osal_semaphore_create(&handle, ceiling, ceiling).ok());
        CHECK(osal_semaphore_give(&handle) == microsal::error_code::overflow);
        for (unsigned i = 0U; i < ceiling; ++i)
            REQUIRE(osal_semaphore_take(&handle, microsal::NO_WAIT).ok());
        CHECK(osal_semaphore_take(&handle, microsal::NO_WAIT) == microsal::error_code::would_block);
        REQUIRE(osal_semaphore_destroy(&handle).ok());
        CHECK(osal_semaphore_create(&handle, ceiling + 1U, ceiling) == microsal::error_code::invalid_argument);
    }
}

TEST_CASE("freertos/thread: detach before and after completion reuses contexts")
{
    constexpr unsigned              iterations = 24U;
    alignas(16) static std::uint8_t stacks[iterations][65536];
    microsal::semaphore             gate{microsal::semaphore_type::binary, 0U};
    std::atomic<unsigned>           completed{0U};
    struct context
    {
        microsal::semaphore*   gate;
        std::atomic<unsigned>* completed;
        bool                   wait;
    } ctx{&gate, &completed, false};
    for (unsigned i = 0U; i < iterations; ++i)
    {
        ctx.wait = (i % 2U) != 0U;
        microsal::thread_config cfg{};
        cfg.entry = [](void* arg)
        {
            auto* c = static_cast<context*>(arg);
            if (c->wait)
                c->gate->take();
            c->completed->fetch_add(1U);
        };
        cfg.arg         = &ctx;
        cfg.priority    = microsal::PRIORITY_HIGHEST;
        cfg.stack       = stacks[i];
        cfg.stack_bytes = sizeof(stacks[i]);
        microsal::thread worker;
        REQUIRE(worker.create(cfg).ok());
        if (!ctx.wait)
            CHECK(completed.load() == i + 1U);
        REQUIRE(worker.detach().ok());
        if (ctx.wait)
            gate.give();
        CHECK(completed.load() == i + 1U);
    }
}

TEST_CASE("freertos/pools: competing tasks churn primitive controls")
{
    constexpr unsigned              workers = 4U;
    alignas(16) static std::uint8_t stacks[workers][65536];
    microsal::thread                threads[workers];
    microsal::semaphore             start{microsal::semaphore_type::counting, 0U, workers};
    std::atomic<unsigned>           failures{0U};
    struct context
    {
        microsal::semaphore*   start;
        std::atomic<unsigned>* failures;
    } ctx{&start, &failures};
    for (unsigned i = 0U; i < workers; ++i)
    {
        microsal::thread_config cfg{};
        cfg.entry = [](void* arg)
        {
            auto* c = static_cast<context*>(arg);
            c->start->take();
            for (unsigned j = 0U; j < 100U; ++j)
            {
                microsal::mutex              mutex;
                microsal::semaphore          semaphore{microsal::semaphore_type::binary, 0U};
                microsal::queue<unsigned, 2> queue;
                microsal::event_flags        events;
                microsal::stream_buffer<16>  stream;
                microsal::message_buffer<16> message;
                if (!mutex.valid() || !semaphore.valid() || !queue.valid() || !events.valid() || !stream.valid() ||
                    !message.valid())
                    c->failures->fetch_add(1U);
                if (mutex.valid())
                {
                    mutex.lock();
                    microsal::thread::sleep_for(microsal::milliseconds{1});
                    mutex.unlock();
                }
            }
        };
        cfg.arg         = &ctx;
        cfg.stack       = stacks[i];
        cfg.stack_bytes = sizeof(stacks[i]);
        REQUIRE(threads[i].create(cfg).ok());
    }
    for (unsigned i = 0U; i < workers; ++i)
        start.give();
    for (auto& thread : threads)
        REQUIRE(thread.join().ok());
    CHECK(failures.load() == 0U);
}

TEST_CASE("freertos/thread: join reclaims native task before static stack reuse")
{
    alignas(16) static std::uint8_t stack[65536];
    std::atomic<unsigned>           completed{0U};
    const UBaseType_t               baseline = uxTaskGetNumberOfTasks();
    for (unsigned i = 0U; i < 100U; ++i)
    {
        microsal::thread_config cfg{};
        cfg.entry       = [](void* arg) { static_cast<std::atomic<unsigned>*>(arg)->fetch_add(1U); };
        cfg.arg         = &completed;
        cfg.stack       = stack;
        cfg.stack_bytes = sizeof(stack);
        cfg.priority    = microsal::PRIORITY_NORMAL;
        microsal::thread worker;
        REQUIRE(worker.create(cfg).ok());
        REQUIRE(worker.join().ok());
        CHECK(completed.load() == i + 1U);
        CHECK(uxTaskGetNumberOfTasks() == baseline);
    }
}

TEST_CASE("freertos/timer: deletion fences callback and storage reuse")
{
    std::atomic<unsigned> callbacks{0U};
    for (unsigned i = 0U; i < 100U; ++i)
    {
        microsal::active_traits::timer_handle_t timer{};
        REQUIRE(osal_timer_create(
                    &timer, "churn", +[](void* arg) { static_cast<std::atomic<unsigned>*>(arg)->fetch_add(1U); },
                    &callbacks, 1U, true)
                    .ok());
        REQUIRE(osal_timer_start(&timer).ok());
        REQUIRE(osal_timer_destroy(&timer).ok());
        CHECK(timer.native == nullptr);
    }
    const unsigned    after_destroy = callbacks.load();
    StaticSemaphore_t storage{};
    SemaphoreHandle_t fence = xSemaphoreCreateBinaryStatic(&storage);
    REQUIRE(fence != nullptr);
    REQUIRE(xTimerPendFunctionCall(
                +[](void* arg, std::uint32_t) { (void)xSemaphoreGive(static_cast<SemaphoreHandle_t>(arg)); }, fence, 0U,
                portMAX_DELAY) == pdPASS);
    REQUIRE(xSemaphoreTake(fence, portMAX_DELAY) == pdTRUE);
    vSemaphoreDelete(fence);
    CHECK(callbacks.load() == after_destroy);
}

TEST_CASE("freertos/timer: callback deletion is rejected without losing ownership")
{
    microsal::semaphore                     done{microsal::semaphore_type::binary, 0U};
    microsal::active_traits::timer_handle_t timer{};
    struct context
    {
        microsal::active_traits::timer_handle_t* timer;
        microsal::semaphore*                     done;
        bool                                     rejected{false};
        bool                                     period_rejected{false};
    } ctx{&timer, &done};
    REQUIRE(osal_timer_create(
                &timer, "self_delete",
                +[](void* arg)
                {
                    auto* c            = static_cast<context*>(arg);
                    c->rejected        = osal_timer_destroy(c->timer) == microsal::error_code::not_supported;
                    c->period_rejected = osal_timer_set_period(c->timer, 2U) == microsal::error_code::not_supported;
                    c->done->give();
                },
                &ctx, 1U, false)
                .ok());
    REQUIRE(osal_timer_start(&timer).ok());
    REQUIRE(done.take_for(microsal::milliseconds{500}));
    CHECK(ctx.rejected);
    CHECK(ctx.period_rejected);
    CHECK(timer.native != nullptr);
    REQUIRE(osal_timer_destroy(&timer).ok());
}

TEST_CASE("freertos/timer: destruction and period fences wait for an in-flight callback")
{
    alignas(16) static std::uint8_t stacks[2][65536];
    for (unsigned operation = 0U; operation < 2U; ++operation)
    {
        microsal::semaphore                     entered{microsal::semaphore_type::binary, 0U};
        microsal::semaphore                     release{microsal::semaphore_type::binary, 0U};
        microsal::semaphore                     completed{microsal::semaphore_type::binary, 0U};
        microsal::active_traits::timer_handle_t timer{};
        struct context
        {
            microsal::semaphore*                     entered;
            microsal::semaphore*                     release;
            microsal::semaphore*                     completed;
            microsal::active_traits::timer_handle_t* timer;
            std::atomic<bool>                        requested{false};
            std::atomic<unsigned>                    callbacks{0U};
            bool                                     destroy;
            bool                                     succeeded{false};
        } ctx{&entered, &release, &completed, &timer, false, 0U, operation == 0U};
        REQUIRE(osal_timer_create(
                    &timer, "in_flight",
                    +[](void* arg)
                    {
                        auto* c = static_cast<context*>(arg);
                        c->callbacks.fetch_add(1U);
                        c->entered->give();
                        // Deliberately hold the daemon to exercise completion fences.
                        c->release->take();
                    },
                    &ctx, 1U, false)
                    .ok());
        REQUIRE(osal_timer_start(&timer).ok());
        REQUIRE(entered.take_for(microsal::milliseconds{500}));

        microsal::thread_config cfg{};
        cfg.entry = [](void* arg)
        {
            auto* c = static_cast<context*>(arg);
            c->requested.store(true);
            c->succeeded = (c->destroy ? osal_timer_destroy(c->timer) : osal_timer_set_period(c->timer, 1U)).ok();
            c->completed->give();
        };
        cfg.arg         = &ctx;
        cfg.stack       = stacks[operation];
        cfg.stack_bytes = sizeof(stacks[operation]);
        cfg.priority    = microsal::PRIORITY_HIGHEST;
        microsal::thread worker;
        REQUIRE(worker.create(cfg).ok());
        REQUIRE(ctx.requested.load());
        CHECK_FALSE(completed.take_for(microsal::milliseconds{10}));
        CHECK(timer.native != nullptr);
        release.give();
        REQUIRE(completed.take_for(microsal::milliseconds{500}));
        REQUIRE(worker.join().ok());
        CHECK(ctx.succeeded);
        CHECK(ctx.callbacks.load() == 1U);
        if (!ctx.destroy)
        {
            CHECK_FALSE(osal_timer_is_active(&timer));
            REQUIRE(osal_timer_destroy(&timer).ok());
        }
        CHECK(timer.native == nullptr);
        microsal::thread::sleep_for(microsal::milliseconds{3});
        CHECK(ctx.callbacks.load() == 1U);
    }
}

TEST_CASE("freertos/timer: inactive period changes never invoke callback")
{
    std::atomic<unsigned>                   callbacks{0U};
    microsal::active_traits::timer_handle_t timer{};
    REQUIRE(osal_timer_create(
                &timer, "inactive_period", +[](void* arg) { static_cast<std::atomic<unsigned>*>(arg)->fetch_add(1U); },
                &callbacks, 1000U, true)
                .ok());
    for (unsigned i = 0U; i < 20U; ++i)
    {
        REQUIRE(osal_timer_set_period(&timer, 1U).ok());
        CHECK_FALSE(osal_timer_is_active(&timer));
        microsal::thread::sleep_for(microsal::milliseconds{3});
        CHECK(callbacks.load() == 0U);
    }
    REQUIRE(osal_timer_start(&timer).ok());
    REQUIRE(osal_timer_stop(&timer).ok());
    REQUIRE(osal_timer_set_period(&timer, 1U).ok());
    CHECK_FALSE(osal_timer_is_active(&timer));
    const unsigned after_stop = callbacks.load();
    microsal::thread::sleep_for(microsal::milliseconds{5});
    CHECK(callbacks.load() == after_stop);
    REQUIRE(osal_timer_destroy(&timer).ok());
}

TEST_CASE("freertos/timer: active period change preserves one-shot mode")
{
    microsal::semaphore   done{microsal::semaphore_type::binary, 0U};
    std::atomic<unsigned> callbacks{0U};
    struct context
    {
        microsal::semaphore*   done;
        std::atomic<unsigned>* callbacks;
    } ctx{&done, &callbacks};
    microsal::active_traits::timer_handle_t timer{};
    REQUIRE(osal_timer_create(
                &timer, "oneshot_period",
                +[](void* arg)
                {
                    auto* c = static_cast<context*>(arg);
                    c->callbacks->fetch_add(1U);
                    c->done->give();
                },
                &ctx, 1000U, false)
                .ok());
    REQUIRE(osal_timer_start(&timer).ok());
    REQUIRE(osal_timer_set_period(&timer, 5U).ok());
    REQUIRE(done.take_for(microsal::milliseconds{500}));
    CHECK_FALSE(done.take_for(microsal::milliseconds{25}));
    CHECK(callbacks.load() == 1U);
    CHECK_FALSE(osal_timer_is_active(&timer));
    REQUIRE(osal_timer_destroy(&timer).ok());
}

TEST_CASE("freertos/semaphore: cross-thread signal")
{
    static microsal::semaphore sig{microsal::semaphore_type::binary, 0U};
    static std::atomic<int>    counter{0};
    REQUIRE(sig.valid());

    constexpr std::size_t           kStack = 65536U;
    alignas(16) static std::uint8_t stack[kStack];
    microsal::thread_config         cfg{};
    cfg.entry = [](void*)
    {
        counter.store(42);
        sig.give();
    };
    cfg.arg         = nullptr;
    cfg.priority    = microsal::PRIORITY_NORMAL;
    cfg.stack       = stack;
    cfg.stack_bytes = kStack;
    cfg.name        = "sem_sig";

    microsal::thread t;
    REQUIRE(t.create(cfg).ok());
    sig.take();
    CHECK(counter.load() == 42);
    (void)t.join();
}

// --------------------------------------------------------------------------
// microsal::queue
// --------------------------------------------------------------------------

TEST_CASE("freertos/queue: send and receive")
{
    microsal::queue<std::uint32_t, 8> q;
    REQUIRE(q.valid());
    CHECK(q.try_send(0xDEADBEEFU));
    std::uint32_t v = 0U;
    CHECK(q.try_receive(v));
    CHECK(v == 0xDEADBEEFU);
    CHECK(q.empty());
}

TEST_CASE("freertos/queue: FIFO ordering")
{
    microsal::queue<std::uint32_t, 8> q;
    REQUIRE(q.valid());
    for (std::uint32_t i = 1U; i <= 4U; ++i)
        REQUIRE(q.try_send(i));
    for (std::uint32_t e = 1U; e <= 4U; ++e)
    {
        std::uint32_t v = 0U;
        REQUIRE(q.try_receive(v));
        CHECK(v == e);
    }
}

TEST_CASE("freertos/queue: full detection")
{
    microsal::queue<std::uint8_t, 4> q;
    REQUIRE(q.valid());
    for (int i = 0; i < 4; ++i)
        REQUIRE(q.try_send(static_cast<std::uint8_t>(i)));
    CHECK(q.full());
    CHECK_FALSE(q.try_send(static_cast<std::uint8_t>(99)));
}

// --------------------------------------------------------------------------
// microsal::mailbox
// --------------------------------------------------------------------------

TEST_CASE("freertos/mailbox: construction succeeds")
{
    microsal::mailbox<std::uint32_t> mb;
    REQUIRE(mb.valid());
    CHECK(mb.empty());
    CHECK(mb.count() == 0U);
}

TEST_CASE("freertos/mailbox: send and receive single item")
{
    microsal::mailbox<std::uint32_t> mb;
    REQUIRE(mb.valid());

    REQUIRE(mb.send(42U).ok());
    CHECK(mb.full());

    std::uint32_t value = 0U;
    REQUIRE(mb.receive(value).ok());
    CHECK(value == 42U);
    CHECK(mb.empty());
}

TEST_CASE("freertos/mailbox: full detection and aliases")
{
    microsal::mailbox<std::uint32_t> mb;
    REQUIRE(mb.valid());

    REQUIRE(mb.post(7U).ok());
    CHECK_FALSE(mb.try_post(8U));

    std::uint32_t peeked = 0U;
    REQUIRE(mb.peek(peeked));
    CHECK(peeked == 7U);
    CHECK(mb.count() == 1U);
}

TEST_CASE("freertos/mailbox: cross-thread send and receive")
{
    static microsal::mailbox<std::uint32_t> mb;
    REQUIRE(mb.valid());

    constexpr std::size_t           kStack = 65536U;
    alignas(16) static std::uint8_t stack[kStack];

    microsal::thread_config cfg{};
    cfg.entry       = [](void*) { (void)mb.send(99U); };
    cfg.arg         = nullptr;
    cfg.priority    = microsal::PRIORITY_NORMAL;
    cfg.stack       = stack;
    cfg.stack_bytes = kStack;
    cfg.name        = "mb_prod";

    microsal::thread t;
    REQUIRE(t.create(cfg).ok());

    std::uint32_t value = 0U;
    REQUIRE(mb.receive(value).ok());
    CHECK(value == 99U);
    (void)t.join();
}

// --------------------------------------------------------------------------
// microsal::timer
// --------------------------------------------------------------------------

TEST_CASE("freertos/timer: one-shot fires once")
{
    if constexpr (!microsal::active_capabilities::has_timer)
    {
        MESSAGE("Skipped — backend lacks timers");
        return;
    }

    static std::atomic<int> fire_count{0};
    fire_count.store(0);
    microsal::timer tmr{+[](void*) { fire_count.fetch_add(1); }, nullptr, microsal::milliseconds{50},
                        microsal::timer_mode::one_shot, "fr_tmr"};
    REQUIRE(tmr.valid());
    REQUIRE(tmr.start().ok());
    microsal::thread::sleep_for(microsal::milliseconds{200});
    CHECK(fire_count.load() == 1);
}

TEST_CASE("freertos/timer: periodic fires multiple times")
{
    if constexpr (!microsal::active_capabilities::has_timer)
    {
        MESSAGE("Skipped — backend lacks timers");
        return;
    }

    static std::atomic<int> tick_count{0};
    tick_count.store(0);
    microsal::timer tmr{+[](void*) { tick_count.fetch_add(1); }, nullptr, microsal::milliseconds{40},
                        microsal::timer_mode::periodic, "fr_tick"};
    REQUIRE(tmr.valid());
    REQUIRE(tmr.start().ok());
    microsal::thread::sleep_for(microsal::milliseconds{250});
    REQUIRE(tmr.stop().ok());
    CHECK(tick_count.load() >= 4);
}

// --------------------------------------------------------------------------
// microsal::event_flags
// --------------------------------------------------------------------------

TEST_CASE("freertos/event_flags: set and get")
{
    microsal::event_flags ef;
    REQUIRE(ef.valid());
    (void)ef.set(0b1010U);
    CHECK((ef.get() & 0b1010U) == 0b1010U);
}

TEST_CASE("freertos/event_flags: reserved bits never reach the kernel")
{
    microsal::event_flags flags;
    REQUIRE(flags.valid());
    constexpr auto reserved = 1U << microsal::EVENT_BITS_MAX;
    CHECK(flags.set(reserved) == microsal::error_code::invalid_argument);
    CHECK(flags.clear(reserved) == microsal::error_code::invalid_argument);
    CHECK(flags.set_isr(reserved) == microsal::error_code::invalid_argument);
    CHECK(flags.wait_any(reserved, nullptr, false, microsal::milliseconds{0}) ==
          microsal::error_code::invalid_argument);
    microsal::object_wait_set waiters;
    CHECK(waiters.add_all(flags, reserved, 1) == microsal::error_code::invalid_argument);
    CHECK(flags.set(microsal::EVENT_BITS_MASK).ok());
    CHECK(flags.get() == microsal::EVENT_BITS_MASK);
}

TEST_CASE("freertos/event_flags: ISR submission reports a full timer queue")
{
    microsal::event_flags flags;
    REQUIRE(flags.valid());
    const auto noop = +[](void*, std::uint32_t) {};
    vTaskSuspendAll();
    BaseType_t status = pdPASS;
    for (unsigned i = 0; i <= configTIMER_QUEUE_LENGTH && status == pdPASS; ++i)
    {
        status = xTimerPendFunctionCall(noop, nullptr, 0, 0);
    }
    const auto rejected = flags.set_isr(1U);
    (void)xTaskResumeAll();
    vTaskDelay(5);
    REQUIRE(status == pdFAIL);
    CHECK(rejected == microsal::error_code::out_of_resources);
    CHECK(flags.get() == 0U);
    REQUIRE(flags.set_isr(2U).ok());
    vTaskDelay(5);
    CHECK(flags.get() == 2U);
}

TEST_CASE("freertos/event_flags: wait_any immediate")
{
    microsal::event_flags ef;
    REQUIRE(ef.valid());
    (void)ef.set(0x0FU);
    microsal::event_bits_t actual = 0U;
    auto                   r      = ef.wait_any(0x0FU, &actual, /*clear_on_exit=*/true, microsal::milliseconds{0});
    REQUIRE(r.ok());
    CHECK((actual & 0x0FU) == 0x0FU);
}

TEST_CASE("freertos/event_flags: cross-thread set")
{
    static microsal::event_flags ef;
    REQUIRE(ef.valid());

    constexpr std::size_t           kStack = 65536U;
    alignas(16) static std::uint8_t stack[kStack];
    microsal::thread_config         cfg{};
    cfg.entry = [](void*)
    {
        microsal::thread::sleep_for(microsal::milliseconds{30});
        (void)ef.set(0x01U);
    };
    cfg.arg         = nullptr;
    cfg.priority    = microsal::PRIORITY_NORMAL;
    cfg.stack       = stack;
    cfg.stack_bytes = kStack;
    cfg.name        = "ef_set";

    microsal::thread t;
    REQUIRE(t.create(cfg).ok());
    auto r = ef.wait_any(0x01U, nullptr, false, microsal::milliseconds{500});
    CHECK(r.ok());
    (void)t.join();
}

// --------------------------------------------------------------------------
// microsal::stream_buffer
// --------------------------------------------------------------------------

TEST_CASE("freertos/stream_buffer: construction and basic send/receive")
{
    microsal::stream_buffer<64> sb;
    REQUIRE(sb.valid());
    CHECK(sb.empty());

    const std::uint8_t tx[4] = {11U, 22U, 33U, 44U};
    REQUIRE(sb.try_send(tx, sizeof(tx)));
    CHECK(sb.available() == sizeof(tx));

    std::uint8_t      rx[4]{};
    const std::size_t n = sb.try_receive(rx, sizeof(rx));
    CHECK(n == sizeof(tx));
    CHECK(std::memcmp(tx, rx, sizeof(tx)) == 0);
    CHECK(sb.empty());
}

TEST_CASE("freertos/stream_buffer: bounded control pool recovers after exhaustion")
{
#if !defined(OSAL_FREERTOS_DYNAMIC_ALLOC)
    // Leave just one slot in the simulator's 32-semaphore pool.
    microsal::active_traits::semaphore_handle_t held[32]{};
    unsigned                                    count = 0;
    while (count < 32 && osal_semaphore_create(&held[count], 0, 1).ok())
    {
        ++count;
    }
    REQUIRE(count >= 2);
    CHECK(osal_semaphore_destroy(&held[--count]).ok());
    microsal::stream_buffer<4> rejected;
    CHECK_FALSE(rejected.valid());
    CHECK(osal_semaphore_create(&held[count], 0, 1).ok());
    ++count;
    while (count != 0)
    {
        CHECK(osal_semaphore_destroy(&held[--count]).ok());
    }
#endif
    {
        microsal::stream_buffer<4> streams[9];
        CHECK(streams[7].valid());
        CHECK_FALSE(streams[8].valid());
    }
    microsal::stream_buffer<4> recovered;
    CHECK(recovered.valid());
}

TEST_CASE("freertos/stream_buffer: full rejection")
{
    microsal::stream_buffer<4> sb;
    REQUIRE(sb.valid());
    const std::uint8_t data[4]{};
    REQUIRE(sb.try_send(data, sizeof(data)));
    CHECK(sb.full());
    CHECK_FALSE(sb.try_send(data, 1U));
}

TEST_CASE("freertos/stream_buffer: reset")
{
    microsal::stream_buffer<32> sb;
    REQUIRE(sb.valid());
    const std::uint8_t data[8]{};
    REQUIRE(sb.try_send(data, sizeof(data)));
    REQUIRE(sb.reset().ok());
    CHECK(sb.empty());
}

TEST_CASE("freertos/stream_buffer: send_isr / receive_isr round-trip")
{
    microsal::stream_buffer<64> sb;
    REQUIRE(sb.valid());
    const std::uint8_t tx[4] = {0xAAU, 0xBBU, 0xCCU, 0xDDU};
    REQUIRE(sb.send_isr(tx, sizeof(tx)).ok());
    std::uint8_t rx[4]{};
    CHECK(sb.receive_isr(rx, sizeof(rx)) == sizeof(tx));
    CHECK(std::memcmp(tx, rx, sizeof(tx)) == 0);
}

// --------------------------------------------------------------------------
// microsal::message_buffer
// --------------------------------------------------------------------------

TEST_CASE("freertos/message_buffer: send and receive")
{
    microsal::message_buffer<64> mb;
    REQUIRE(mb.valid());

    const std::uint8_t tx[6] = {1U, 2U, 3U, 4U, 5U, 6U};
    REQUIRE(mb.try_send(tx, sizeof(tx)));
    CHECK(mb.next_message_size() == sizeof(tx));

    std::uint8_t      rx[8]{};
    const std::size_t n = mb.try_receive(rx, sizeof(rx));
    REQUIRE(n == sizeof(tx));
    CHECK(std::memcmp(tx, rx, sizeof(tx)) == 0);
    CHECK(mb.empty());
}

TEST_CASE("freertos/message_buffer: FIFO ordering")
{
    microsal::message_buffer<128> mb;
    REQUIRE(mb.valid());
    for (std::uint8_t i = 1U; i <= 4U; ++i)
        REQUIRE(mb.try_send(&i, 1U));
    for (std::uint8_t e = 1U; e <= 4U; ++e)
    {
        std::uint8_t rx = 0U;
        REQUIRE(mb.try_receive(&rx, 1U) == 1U);
        CHECK(rx == e);
    }
    CHECK(mb.empty());
}

// --------------------------------------------------------------------------
// microsal::ring_buffer  (header-only, backend-independent)
// --------------------------------------------------------------------------

TEST_CASE("freertos/ring_buffer: push/pop FIFO")
{
    microsal::ring_buffer<std::uint32_t, 8> rb;
    for (std::uint32_t i = 0U; i < 8U; ++i)
        CHECK(rb.try_push(i));
    CHECK(rb.full());
    for (std::uint32_t e = 0U; e < 8U; ++e)
    {
        std::uint32_t v = 0xFFFFFFFFU;
        CHECK(rb.try_pop(v));
        CHECK(v == e);
    }
    CHECK(rb.empty());
}

// --------------------------------------------------------------------------
// microsal::thread
// --------------------------------------------------------------------------

TEST_CASE("freertos/thread: create and join")
{
    static std::atomic<int>         counter{0};
    constexpr std::size_t           kStack = 65536U;
    alignas(16) static std::uint8_t stack[kStack];

    microsal::thread_config cfg{};
    cfg.entry       = [](void*) { counter.store(99); };
    cfg.arg         = nullptr;
    cfg.priority    = microsal::PRIORITY_NORMAL;
    cfg.stack       = stack;
    cfg.stack_bytes = kStack;
    cfg.name        = "fr_thread";

    microsal::thread t;
    REQUIRE(t.create(cfg).ok());
    REQUIRE(t.join().ok());
    CHECK(counter.load() == 99);
}

TEST_CASE("freertos/thread: sleep_for is non-trivial")
{
    const auto before = microsal::monotonic_clock::now();
    microsal::thread::sleep_for(microsal::milliseconds{50});
    const auto after   = microsal::monotonic_clock::now();
    const auto elapsed = std::chrono::duration_cast<microsal::milliseconds>(after - before);
    CHECK(elapsed.count() >= 40);  // allow ± 20 % jitter
}

TEST_CASE("freertos/thread: task notification round-trip")
{
    if constexpr (!microsal::thread::supports_task_notification)
    {
        MESSAGE("Skipped — backend lacks task notifications");
        return;
    }

    microsal::semaphore        ready{microsal::semaphore_type::binary, 0U};
    microsal::semaphore        done{microsal::semaphore_type::binary, 0U};
    std::atomic<std::uint32_t> received{0U};
    REQUIRE(ready.valid());
    REQUIRE(done.valid());

    struct ctx_t
    {
        microsal::semaphore*        ready;
        microsal::semaphore*        done;
        std::atomic<std::uint32_t>* received;
    } ctx{&ready, &done, &received};

    constexpr std::size_t           kStack = 65536U;
    alignas(16) static std::uint8_t stack[kStack];
    microsal::thread_config         cfg{};
    cfg.entry = [](void* arg)
    {
        auto* ctx = static_cast<ctx_t*>(arg);
        ctx->ready->give();
        std::uint32_t value = 0U;
        if (microsal::thread::wait_for_notification(microsal::milliseconds{2000}, &value).ok())
        {
            ctx->received->store(value);
        }
        ctx->done->give();
    };
    cfg.arg         = &ctx;
    cfg.priority    = microsal::PRIORITY_NORMAL;
    cfg.stack       = stack;
    cfg.stack_bytes = kStack;
    cfg.name        = "fr_notify";

    microsal::thread t;
    REQUIRE(t.create(cfg).ok());
    REQUIRE(ready.take_for(microsal::milliseconds{2000}));
    REQUIRE(t.notify(0xA5A5U).ok());
    REQUIRE(done.take_for(microsal::milliseconds{2000}));
    CHECK(received.load() == 0xA5A5U);
    REQUIRE(t.join().ok());
}

TEST_CASE("freertos/thread: stack watermark")
{
    std::size_t unsupported_bytes = 0U;
    if constexpr (!microsal::thread::supports_stack_watermark)
    {
        CHECK(microsal::this_thread::stack_low_watermark_bytes(unsupported_bytes) ==
              microsal::error_code::not_supported);
        return;
    }

    microsal::semaphore ready{microsal::semaphore_type::binary, 0U};
    microsal::semaphore release{microsal::semaphore_type::binary, 0U};
    REQUIRE(ready.valid());
    REQUIRE(release.valid());

    struct ctx_t
    {
        microsal::semaphore* ready;
        microsal::semaphore* release;
    } ctx{&ready, &release};

    constexpr std::size_t           kStack = 65536U;
    alignas(16) static std::uint8_t stack[kStack];
    microsal::thread_config         cfg{};
    cfg.entry = [](void* arg)
    {
        auto* c = static_cast<ctx_t*>(arg);
        c->ready->give();
        (void)c->release->take_for(microsal::milliseconds{2000});
    };
    cfg.arg         = &ctx;
    cfg.priority    = microsal::PRIORITY_NORMAL;
    cfg.stack       = stack;
    cfg.stack_bytes = kStack;
    cfg.name        = "fr_stackdiag";

    microsal::thread t;
    REQUIRE(t.create(cfg).ok());
    REQUIRE(ready.take_for(microsal::milliseconds{2000}));

    std::size_t current_unused = 0U;
    std::size_t worker_unused  = 0U;
    CHECK(microsal::this_thread::stack_low_watermark_bytes(current_unused).ok());
    CHECK(t.stack_low_watermark_bytes(worker_unused).ok());
    CHECK(current_unused > 0U);
    CHECK(worker_unused > 0U);

    release.give();
    REQUIRE(t.join().ok());
}

TEST_CASE("freertos/thread: introspection")
{
    if constexpr (microsal::thread_identity_query_capability<microsal::active_backend>::value)
    {
        CHECK(microsal::this_thread::get_id() != microsal::INVALID_THREAD_ID);
    }
    else
    {
        CHECK(microsal::this_thread::get_id() == microsal::INVALID_THREAD_ID);
    }

    if constexpr (microsal::thread_priority_query_capability<microsal::active_backend>::value)
    {
        microsal::priority_t current_priority = microsal::PRIORITY_LOWEST;
        CHECK(microsal::this_thread::get_priority(current_priority).ok());
        CHECK(current_priority >= microsal::PRIORITY_LOWEST);
        CHECK(current_priority <= microsal::PRIORITY_HIGHEST);
    }
    else
    {
        microsal::priority_t current_priority = microsal::PRIORITY_LOWEST;
        CHECK(microsal::this_thread::get_priority(current_priority) == microsal::error_code::not_supported);
    }

    std::uint32_t current_cpu = 0U;
    CHECK(microsal::this_thread::get_cpu(current_cpu) == microsal::error_code::not_supported);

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

    constexpr std::size_t           kStack = 65536U;
    alignas(16) static std::uint8_t stack[kStack];
    microsal::thread_config         cfg{};
    cfg.entry = [](void* arg)
    {
        auto* c       = static_cast<ctx_t*>(arg);
        *c->worker_id = microsal::this_thread::get_id();
        c->ready->give();
        (void)c->release->take_for(microsal::milliseconds{2000});
    };
    cfg.arg         = &ctx;
    cfg.priority    = microsal::PRIORITY_NORMAL;
    cfg.stack       = stack;
    cfg.stack_bytes = kStack;
    cfg.name        = "fr_introspect";

    microsal::thread t;
    REQUIRE(t.create(cfg).ok());
    REQUIRE(ready.take_for(microsal::milliseconds{2000}));

    if constexpr (microsal::thread_identity_query_capability<microsal::active_backend>::value)
    {
        CHECK(t.id() != microsal::INVALID_THREAD_ID);
        CHECK(t.id() == worker_id);
    }
    else
    {
        CHECK(t.id() == microsal::INVALID_THREAD_ID);
    }

    if constexpr (microsal::thread_priority_query_capability<microsal::active_backend>::value)
    {
        microsal::priority_t worker_priority = microsal::PRIORITY_LOWEST;
        CHECK(t.get_priority(worker_priority).ok());
        CHECK(worker_priority >= microsal::PRIORITY_LOWEST);
        CHECK(worker_priority <= microsal::PRIORITY_HIGHEST);
    }

    release.give();
    REQUIRE(t.join().ok());
}

TEST_CASE("freertos/thread: priority readback round-trips and out-of-range values clamp")
{
    if constexpr (!microsal::thread_priority_query_capability<microsal::active_backend>::value)
    {
        return;
    }

    microsal::semaphore ready{microsal::semaphore_type::binary, 0U};
    microsal::semaphore release{microsal::semaphore_type::binary, 0U};
    REQUIRE(ready.valid());
    REQUIRE(release.valid());

    struct ctx_t
    {
        microsal::semaphore* ready;
        microsal::semaphore* release;
        TaskHandle_t         task;
    };
    ctx_t ctx{&ready, &release, nullptr};

    constexpr std::size_t           kStack = 65536U;
    alignas(16) static std::uint8_t stack[kStack];
    microsal::thread_config         cfg{};
    cfg.entry = [](void* arg)
    {
        auto* c = static_cast<ctx_t*>(arg);
        c->task = xTaskGetCurrentTaskHandle();
        c->ready->give();
        (void)c->release->take_for(microsal::milliseconds{5000});
    };
    cfg.arg         = &ctx;
    cfg.priority    = microsal::PRIORITY_NORMAL;
    cfg.stack       = stack;
    cfg.stack_bytes = kStack;
    cfg.name        = "fr_priority";

    microsal::thread t;
    REQUIRE(t.create(cfg).ok());
    REQUIRE(ready.take_for(microsal::milliseconds{2000}));

    int                  levels   = 0;
    microsal::priority_t previous = -1;
    for (microsal::priority_t priority = microsal::PRIORITY_LOWEST; priority <= microsal::PRIORITY_HIGHEST; ++priority)
    {
        REQUIRE(t.set_priority(priority).ok());
        const UBaseType_t native = uxTaskPriorityGet(ctx.task);

        microsal::priority_t readback = -1;
        REQUIRE(t.get_priority(readback).ok());
        CHECK(readback <= priority);
        REQUIRE(t.set_priority(readback).ok());
        CHECK(uxTaskPriorityGet(ctx.task) == native);

        microsal::priority_t again = -1;
        REQUIRE(t.get_priority(again).ok());
        CHECK(again == readback);
        if (readback != previous)
        {
            ++levels;
            previous = readback;
        }
    }
    CHECK(levels == static_cast<int>(configMAX_PRIORITIES));

    REQUIRE(t.set_priority(microsal::PRIORITY_HIGHEST + 45).ok());
    CHECK(uxTaskPriorityGet(ctx.task) == static_cast<UBaseType_t>(configMAX_PRIORITIES - 1));
    REQUIRE(t.set_priority(microsal::PRIORITY_LOWEST - 5).ok());
    CHECK(uxTaskPriorityGet(ctx.task) == 0U);

    release.give();
    REQUIRE(t.join().ok());
}

// --------------------------------------------------------------------------
// microsal::condvar
// --------------------------------------------------------------------------

TEST_CASE("freertos/condvar: cross-thread notify")
{
    static microsal::mutex   m;
    static microsal::condvar cv;
    REQUIRE(m.valid());
    REQUIRE(cv.valid());

    static bool ready = false;

    constexpr std::size_t           kStack = 65536U;
    alignas(16) static std::uint8_t stack[kStack];
    microsal::thread_config         cfg{};
    cfg.entry = [](void*)
    {
        microsal::thread::sleep_for(microsal::milliseconds{30});
        {
            microsal::mutex::lock_guard lk{m};
            ready = true;
        }
        cv.notify_one();
    };
    cfg.arg         = nullptr;
    cfg.priority    = microsal::PRIORITY_NORMAL;
    cfg.stack       = stack;
    cfg.stack_bytes = kStack;
    cfg.name        = "cv_notify";

    microsal::thread t;
    REQUIRE(t.create(cfg).ok());

    {
        microsal::mutex::lock_guard lk{m};
        cv.wait(m, [] { return ready; });
    }
    CHECK(ready);

    (void)t.join();
}

// --------------------------------------------------------------------------
// microsal::barrier
// --------------------------------------------------------------------------

TEST_CASE("freertos/barrier: two-thread rendezvous")
{
    microsal::barrier barr{2U};
    std::atomic<int>  passed{0};
    REQUIRE(barr.valid());

    struct ctx_t
    {
        microsal::barrier* barrier;
        std::atomic<int>*  passed;
    } ctx{&barr, &passed};

    auto worker = [](void* arg)
    {
        auto*                  ctx = static_cast<ctx_t*>(arg);
        const microsal::result r   = ctx->barrier->wait();
        if (r.ok() || (r == microsal::error_code::barrier_serial))
        {
            ctx->passed->fetch_add(1);
        }
    };

    constexpr std::size_t           kStack = 65536U;
    alignas(16) static std::uint8_t stack_a[kStack];
    alignas(16) static std::uint8_t stack_b[kStack];
    microsal::thread_config         cfg{};
    cfg.entry       = worker;
    cfg.arg         = &ctx;
    cfg.priority    = microsal::PRIORITY_NORMAL;
    cfg.stack       = stack_a;
    cfg.stack_bytes = kStack;
    cfg.name        = "fr_barr_a";

    microsal::thread ta;
    microsal::thread tb;
    REQUIRE(ta.create(cfg).ok());
    cfg.stack = stack_b;
    cfg.name  = "fr_barr_b";
    REQUIRE(tb.create(cfg).ok());

    REQUIRE(ta.join().ok());
    REQUIRE(tb.join().ok());
    CHECK(passed.load() == 2);
}

// --------------------------------------------------------------------------
// microsal::notification
// --------------------------------------------------------------------------

TEST_CASE("freertos/notification: notify and wait round-trip")
{
    static microsal::notification<2> note;
    REQUIRE(note.valid());

    static microsal::semaphore        ready{microsal::semaphore_type::binary, 0U};
    static microsal::semaphore        done{microsal::semaphore_type::binary, 0U};
    static std::atomic<std::uint32_t> received{0U};
    static std::atomic<bool>          wait_ok{false};
    REQUIRE(ready.valid());
    REQUIRE(done.valid());
    received.store(0U);
    wait_ok.store(false);

    constexpr std::size_t           kStack = 65536U;
    alignas(16) static std::uint8_t stack[kStack];
    microsal::thread_config         cfg{};
    cfg.entry = [](void* arg)
    {
        auto* n = static_cast<microsal::notification<2>*>(arg);
        ready.give();
        std::uint32_t value = 0U;
        wait_ok.store(n->wait(1U, microsal::milliseconds{2000}, &value).ok());
        if (wait_ok.load())
        {
            received.store(value);
        }
        done.give();
    };
    cfg.arg         = &note;
    cfg.priority    = microsal::PRIORITY_NORMAL;
    cfg.stack       = stack;
    cfg.stack_bytes = kStack;
    cfg.name        = "fr_note";

    microsal::thread t;
    REQUIRE(t.create(cfg).ok());
    REQUIRE(ready.take_for(microsal::milliseconds{2000}));
    REQUIRE(note.notify(0xA5A5U, microsal::notification_action::overwrite, 1U).ok());
    REQUIRE(done.take_for(microsal::milliseconds{2000}));
    CHECK(wait_ok.load());
    CHECK(received.load() == 0xA5A5U);
    CHECK_FALSE(note.pending(1U));
    (void)t.join();
}

TEST_CASE("freertos/notification: set_bits increment and no_overwrite")
{
    microsal::notification<1> note;
    REQUIRE(note.valid());
    REQUIRE(note.notify(0x01U, microsal::notification_action::overwrite, 0U).ok());
    REQUIRE(note.notify(0x04U, microsal::notification_action::set_bits, 0U).ok());
    REQUIRE(note.notify(0U, microsal::notification_action::increment, 0U).ok());
    CHECK(note.peek(0U) == 0x06U);
    CHECK(note.notify(0x10U, microsal::notification_action::no_overwrite, 0U) == microsal::error_code::would_block);
}

// --------------------------------------------------------------------------
// microsal::delayable_work
// --------------------------------------------------------------------------

TEST_CASE("freertos/delayable_work: schedule and flush executes callback")
{
    if constexpr (!microsal::delayable_work::is_supported)
    {
        MESSAGE("Skipped - backend does not support delayable work");
        return;
    }

    constexpr std::size_t           kStack = 65536U;
    alignas(16) static std::uint8_t wq_stack[kStack];
    microsal::work_queue            wq{wq_stack, sizeof(wq_stack), 8U, "fr_dw_wq"};
    REQUIRE(wq.valid());

    static std::atomic<int> count{0};
    count.store(0);

    microsal::delayable_work work{wq, +[](void*) { count.fetch_add(1); }, nullptr, "fr_dw"};
    REQUIRE(work.valid());

    REQUIRE(work.schedule(microsal::milliseconds{25}).ok());
    REQUIRE(work.flush(microsal::milliseconds{2000}).ok());
    CHECK(count.load() == 1);
    CHECK_FALSE(work.pending());
}

// --------------------------------------------------------------------------
// microsal::object_wait_set
// --------------------------------------------------------------------------

TEST_CASE("freertos/object_wait_set: queue readiness returns registered id")
{
    microsal::object_wait_set          ws;
    microsal::queue<std::uint32_t, 4U> q;
    REQUIRE(q.valid());
    REQUIRE(ws.add(q, 17).ok());
    REQUIRE(q.send(123U).ok());

    int         ready_ids[4]{};
    std::size_t n_ready = 0U;
    REQUIRE(ws.wait(ready_ids, 4U, n_ready, microsal::milliseconds{200}).ok());
    CHECK(n_ready == 1U);
    CHECK(ready_ids[0] == 17);
}

// --------------------------------------------------------------------------
// microsal::thread_local_data
// --------------------------------------------------------------------------

TEST_CASE("freertos/thread_local_data: per-thread isolation")
{
    microsal::thread_local_data tld;
    REQUIRE(tld.valid());
    tld.set(reinterpret_cast<void*>(0xCAFEBABEUL));

    static std::atomic<bool>        other_saw_null{false};
    constexpr std::size_t           kStack = 65536U;
    alignas(16) static std::uint8_t stack[kStack];
    microsal::thread_config         cfg{};
    cfg.entry = [](void* arg)
    {
        auto* tld_p = static_cast<microsal::thread_local_data*>(arg);
        other_saw_null.store(tld_p->get() == nullptr);
    };
    cfg.arg         = &tld;
    cfg.priority    = microsal::PRIORITY_NORMAL;
    cfg.stack       = stack;
    cfg.stack_bytes = kStack;
    cfg.name        = "tld_probe";

    microsal::thread t;
    REQUIRE(t.create(cfg).ok());
    (void)t.join();

    CHECK(other_saw_null.load());
    CHECK(tld.get() == reinterpret_cast<void*>(0xCAFEBABEUL));
}

// --------------------------------------------------------------------------
// result / error_code  (header-only)
// --------------------------------------------------------------------------

TEST_CASE("freertos/result: ok and error codes")
{
    const microsal::result ok{};
    const microsal::result err{microsal::error_code::timeout};
    CHECK(ok.ok());
    CHECK_FALSE(err.ok());
    CHECK(err.code() == microsal::error_code::timeout);
}

// --------------------------------------------------------------------------
// microsal::memory_pool
// --------------------------------------------------------------------------

TEST_CASE("freertos/memory_pool: alloc and free")
{
    alignas(std::uint32_t) static std::uint8_t pool_storage[sizeof(std::uint32_t) * 8U];
    microsal::memory_pool                      pool{pool_storage, sizeof(pool_storage), sizeof(std::uint32_t), 8U};
    REQUIRE(pool.valid());
    CHECK(pool.available() == 8U);

    void* p = pool.allocate();
    REQUIRE(p != nullptr);
    CHECK(pool.available() == 7U);
    (void)pool.deallocate(p);
    CHECK(pool.available() == 8U);
}

TEST_CASE("freertos/memory_pool: exhaustion returns nullptr on try_allocate")
{
    alignas(std::uint32_t) static std::uint8_t pool_storage[sizeof(std::uint32_t) * 2U];
    microsal::memory_pool                      pool{pool_storage, sizeof(pool_storage), sizeof(std::uint32_t), 2U};
    REQUIRE(pool.valid());

    void* p1 = pool.allocate();
    void* p2 = pool.allocate();
    REQUIRE(p1 != nullptr);
    REQUIRE(p2 != nullptr);

    void* p3 = pool.allocate();  // returns nullptr when exhausted
    CHECK(p3 == nullptr);

    (void)pool.deallocate(p1);
    (void)pool.deallocate(p2);
}
#include "../../lifecycle_checks.hpp"
