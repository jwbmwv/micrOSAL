// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include <microsal/bus/osal_signal.hpp>
#include <microsal/delayable_work.hpp>
#include <microsal/osal_c.h>

#include <atomic>
#include <csignal>
#include <limits>
#include <new>
#include <sys/resource.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace
{
std::atomic<std::int64_t>                now_ms{0};
std::atomic<microsal::tick_t>            now_ticks{0};
std::atomic<std::uint32_t>               tick_period_us{1000U};
std::atomic<bool>                        clock_stub{false};
bool                                     fail_create    = false;
bool                                     fail_stop      = false;
bool                                     fail_destroy   = false;
bool                                     fail_submit    = false;
osal_timer_callback_t                    saved_callback = nullptr;
void*                                    saved_argument = nullptr;
microsal::active_traits::timer_handle_t* stub_timer     = nullptr;
std::atomic<bool>                        observe_receive{false};
std::atomic<bool>                        receive_entered{false};
std::atomic<bool>                        release_receive{false};
std::atomic<bool>                        exit_from_fatal_hook{false};
}  // namespace

namespace microsal::detail
{
extern "C" void osal_on_fatal(const char* reason) noexcept
{
    if (exit_from_fatal_hook.load())
    {
        _exit(std::strcmp(reason, "microsal::delayable_work destructor could not safely close its timer") == 0 ? 42
                                                                                                               : 43);
    }
    std::abort();
}
}  // namespace microsal::detail

extern "C" std::int64_t osal_test_real_clock_monotonic_ms() noexcept asm("__real_osal_clock_monotonic_ms");
extern "C" std::int64_t osal_test_wrap_clock_monotonic_ms() noexcept asm("__wrap_osal_clock_monotonic_ms");
extern "C" std::int64_t osal_test_wrap_clock_monotonic_ms() noexcept
{
    return clock_stub.load() ? now_ms.load() : osal_test_real_clock_monotonic_ms();
}

extern "C" microsal::tick_t osal_test_real_clock_ticks() noexcept asm("__real_osal_clock_ticks");
extern "C" microsal::tick_t osal_test_wrap_clock_ticks() noexcept asm("__wrap_osal_clock_ticks");
extern "C" microsal::tick_t osal_test_wrap_clock_ticks() noexcept
{
    return clock_stub.load() ? now_ticks.load() : osal_test_real_clock_ticks();
}

extern "C" std::uint32_t osal_test_real_clock_tick_period_us() noexcept asm("__real_osal_clock_tick_period_us");
extern "C" std::uint32_t osal_test_wrap_clock_tick_period_us() noexcept asm("__wrap_osal_clock_tick_period_us");
extern "C" std::uint32_t osal_test_wrap_clock_tick_period_us() noexcept
{
    return clock_stub.load() ? tick_period_us.load() : osal_test_real_clock_tick_period_us();
}

extern "C" microsal::result osal_test_real_queue_create(microsal::active_traits::queue_handle_t*, void*, std::size_t,
                                                        std::size_t) noexcept asm("__real_osal_queue_create");
extern "C" microsal::result osal_test_wrap_queue_create(microsal::active_traits::queue_handle_t*, void*, std::size_t,
                                                        std::size_t) noexcept asm("__wrap_osal_queue_create");
extern "C" microsal::result osal_test_wrap_queue_create(microsal::active_traits::queue_handle_t* handle, void* buffer,
                                                        std::size_t size, std::size_t capacity) noexcept
{
    return fail_create ? microsal::result{microsal::error_code::out_of_resources}
                       : osal_test_real_queue_create(handle, buffer, size, capacity);
}

extern "C" microsal::result osal_test_real_queue_receive(microsal::active_traits::queue_handle_t*, void*,
                                                         microsal::tick_t) noexcept asm("__real_osal_queue_receive");
extern "C" microsal::result osal_test_wrap_queue_receive(microsal::active_traits::queue_handle_t*, void*,
                                                         microsal::tick_t) noexcept asm("__wrap_osal_queue_receive");
extern "C" microsal::result osal_test_wrap_queue_receive(microsal::active_traits::queue_handle_t* handle,
                                                         void* destination, microsal::tick_t timeout) noexcept
{
    if (observe_receive.load())
    {
        receive_entered.store(true);
        while (!release_receive.load())
        {
            std::this_thread::yield();
        }
    }
    return osal_test_real_queue_receive(handle, destination, timeout);
}

extern "C" microsal::result osal_test_real_timer_create(microsal::active_traits::timer_handle_t*, const char*,
                                                        osal_timer_callback_t, void*, microsal::tick_t, bool) noexcept
    asm("__real_osal_timer_create");
extern "C" microsal::result osal_test_wrap_timer_create(microsal::active_traits::timer_handle_t*, const char*,
                                                        osal_timer_callback_t, void*, microsal::tick_t, bool) noexcept
    asm("__wrap_osal_timer_create");
extern "C" microsal::result osal_test_wrap_timer_create(microsal::active_traits::timer_handle_t* handle,
                                                        const char* name, osal_timer_callback_t callback,
                                                        void* argument, microsal::tick_t ticks, bool reload) noexcept
{
    saved_callback = callback;
    saved_argument = argument;
    stub_timer     = handle;
    return osal_test_real_timer_create(handle, name, callback, argument, ticks, reload);
}

extern "C" microsal::result osal_test_real_timer_start(microsal::active_traits::timer_handle_t*) noexcept
    asm("__real_osal_timer_start");
extern "C" microsal::result osal_test_wrap_timer_start(microsal::active_traits::timer_handle_t*) noexcept
    asm("__wrap_osal_timer_start");
extern "C" microsal::result osal_test_wrap_timer_start(microsal::active_traits::timer_handle_t* handle) noexcept
{
    return handle == stub_timer ? microsal::ok() : osal_test_real_timer_start(handle);
}
extern "C" microsal::result osal_test_real_timer_destroy(microsal::active_traits::timer_handle_t*) noexcept
    asm("__real_osal_timer_destroy");
extern "C" microsal::result osal_test_wrap_timer_destroy(microsal::active_traits::timer_handle_t*) noexcept
    asm("__wrap_osal_timer_destroy");
extern "C" microsal::result osal_test_wrap_timer_destroy(microsal::active_traits::timer_handle_t* handle) noexcept
{
    return fail_destroy ? microsal::result{microsal::error_code::permission_denied}
                        : osal_test_real_timer_destroy(handle);
}
extern "C" microsal::result osal_test_real_timer_stop(microsal::active_traits::timer_handle_t*) noexcept
    asm("__real_osal_timer_stop");
extern "C" microsal::result osal_test_wrap_timer_stop(microsal::active_traits::timer_handle_t*) noexcept
    asm("__wrap_osal_timer_stop");
extern "C" microsal::result osal_test_wrap_timer_stop(microsal::active_traits::timer_handle_t* handle) noexcept
{
    if (handle != stub_timer)
    {
        return osal_test_real_timer_stop(handle);
    }
    return fail_stop ? microsal::result{microsal::error_code::permission_denied} : microsal::ok();
}
extern "C" microsal::result osal_test_real_timer_set_period(microsal::active_traits::timer_handle_t*,
                                                            microsal::tick_t) noexcept
    asm("__real_osal_timer_set_period");
extern "C" microsal::result osal_test_wrap_timer_set_period(microsal::active_traits::timer_handle_t*,
                                                            microsal::tick_t) noexcept
    asm("__wrap_osal_timer_set_period");
extern "C" microsal::result osal_test_wrap_timer_set_period(microsal::active_traits::timer_handle_t* handle,
                                                            microsal::tick_t                         ticks) noexcept
{
    return handle == stub_timer ? microsal::ok() : osal_test_real_timer_set_period(handle, ticks);
}
extern "C" microsal::result osal_test_real_work_queue_submit(microsal::active_traits::work_queue_handle_t*,
                                                             osal_work_func_t, void*) noexcept
    asm("__real_osal_work_queue_submit");
extern "C" microsal::result osal_test_wrap_work_queue_submit(microsal::active_traits::work_queue_handle_t*,
                                                             osal_work_func_t, void*) noexcept
    asm("__wrap_osal_work_queue_submit");
extern "C" microsal::result osal_test_wrap_work_queue_submit(microsal::active_traits::work_queue_handle_t* handle,
                                                             osal_work_func_t callback, void* argument) noexcept
{
    return fail_submit ? microsal::result{microsal::error_code::overflow}
                       : osal_test_real_work_queue_submit(handle, callback, argument);
}

TEST_CASE("pubsub: failed backing queue cannot produce a successful subscription")
{
    fail_create = true;
    microsal::osal_signal<int, 2, 2> topic;
    fail_create                = false;
    microsal::subscriber_id id = microsal::invalid_subscriber_id;
    CHECK_FALSE(topic.valid());
    CHECK_FALSE(topic.subscribe(id));
    CHECK(id == microsal::invalid_subscriber_id);
    CHECK(topic.subscriber_count() == 0U);
    CHECK_FALSE(topic.publish(1));
}

TEST_CASE("delayable_work: stop failure, stale expiry and dispatch error retain their contracts")
{
    saved_callback = nullptr;
    microsal::work_queue queue{nullptr, 0U};
    REQUIRE(queue.valid());
    std::atomic<unsigned>    calls{0U};
    microsal::delayable_work work{queue, +[](void* arg) { static_cast<std::atomic<unsigned>*>(arg)->fetch_add(1U); },
                                  &calls};
    REQUIRE(work.valid());
    now_ms.store(1000);
    REQUIRE(saved_callback != nullptr);
    clock_stub.store(true);
    CHECK(work.schedule(microsal::milliseconds{100}).ok());
    fail_stop = true;
    CHECK(work.reschedule(microsal::milliseconds{200}) == microsal::error_code::permission_denied);
    CHECK(work.scheduled());
    CHECK(work.cancel() == microsal::error_code::permission_denied);
    CHECK(work.pending());
    fail_stop = false;
    CHECK(work.reschedule(microsal::milliseconds{200}).ok());
    now_ms.store(1100);
    saved_callback(saved_argument);
    CHECK(work.scheduled());
    CHECK(calls.load() == 0U);
    now_ms.store(1200);
    fail_submit = true;
    saved_callback(saved_argument);
    fail_submit = false;
    CHECK(work.flush(microsal::milliseconds{0}) == microsal::error_code::overflow);
    CHECK_FALSE(work.pending());
    CHECK(work.flush(microsal::milliseconds{0}).ok());
    clock_stub.store(false);
}

TEST_CASE("delayable_work: failed close retains the timer and callback context for retry")
{
    microsal::work_queue queue{nullptr, 0U};
    REQUIRE(queue.valid());
    unsigned                 calls = 0U;
    microsal::delayable_work work{queue, +[](void* arg) { ++*static_cast<unsigned*>(arg); }, &calls};
    REQUIRE(work.valid());
    REQUIRE(work.schedule(microsal::milliseconds{100}).ok());
    fail_destroy = true;
    CHECK(work.close(microsal::milliseconds{0}) == microsal::error_code::permission_denied);
    CHECK(work.valid());
    CHECK(work.scheduled());
    fail_destroy = false;
    CHECK(work.close(microsal::milliseconds{0}).ok());
    CHECK_FALSE(work.valid());
    CHECK_FALSE(work.pending());
    CHECK(work.close().ok());
    CHECK(work.schedule(microsal::milliseconds{0}) == microsal::error_code::not_initialized);
    CHECK(calls == 0U);
}

TEST_CASE("delayable_work: destructor aborts instead of abandoning a failed timer close")
{
    const auto child = fork();
    REQUIRE(child >= 0);
    if (child == 0)
    {
        const rlimit no_core{0, 0};
        if (setrlimit(RLIMIT_CORE, &no_core) != 0)
        {
            _exit(2);
        }
        alarm(3U);
        microsal::work_queue queue{nullptr, 0U};
        if (!queue.valid())
        {
            _exit(2);
        }
        {
            microsal::delayable_work work{queue, +[](void*) {}};
            if (!work.valid())
            {
                _exit(2);
            }
            fail_destroy = true;
        }
        _exit(1);
    }
    int status = 0;
    REQUIRE(waitpid(child, &status, 0) == child);
    REQUIRE(WIFSIGNALED(status));
    CHECK(WTERMSIG(status) == SIGABRT);
}

TEST_CASE("delayable_work: fatal hook runs before the destructor abort fallback")
{
    const auto child = fork();
    REQUIRE(child >= 0);
    if (child == 0)
    {
        const rlimit no_core{0, 0};
        if (setrlimit(RLIMIT_CORE, &no_core) != 0)
        {
            _exit(2);
        }
        alarm(3U);
        microsal::work_queue queue{nullptr, 0U};
        if (!queue.valid())
        {
            _exit(2);
        }
        {
            microsal::delayable_work work{queue, +[](void*) {}};
            if (!work.valid())
            {
                _exit(2);
            }
            fail_destroy = true;
            exit_from_fatal_hook.store(true);
        }
        _exit(1);
    }
    int status = 0;
    REQUIRE(waitpid(child, &status, 0) == child);
    REQUIRE(WIFEXITED(status));
    CHECK(WEXITSTATUS(status) == 42);
}

TEST_CASE("delayable_work: destructor waits for an executing callback before releasing member storage")
{
    microsal::work_queue queue{nullptr, 0U};
    REQUIRE(queue.valid());
    struct context
    {
        std::atomic<bool>     entered{false};
        std::atomic<bool>     release{false};
        std::atomic<bool>     destroying{false};
        std::atomic<bool>     destroyed{false};
        std::atomic<unsigned> calls{0U};
    } ctx;
    alignas(microsal::delayable_work) std::byte storage[sizeof(microsal::delayable_work)];
    auto*                                       work = new (storage) microsal::delayable_work{queue,
                                                        +[](void* arg)
                                                        {
                                                            auto& state = *static_cast<context*>(arg);
                                                            state.entered.store(true);
                                                            while (!state.release.load())
                                                            {
                                                                std::this_thread::yield();
                                                            }
                                                            state.calls.fetch_add(1U);
                                                        },
                                                        &ctx};
    REQUIRE(work->valid());
    REQUIRE(work->schedule(microsal::milliseconds{0}).ok());
    const auto deadline = microsal::monotonic_deadline::after(microsal::milliseconds{1000});
    while (!ctx.entered.load() && !deadline.expired())
    {
        std::this_thread::yield();
    }
    CHECK(ctx.entered.load());
    std::thread destroyer{[&]
                          {
                              ctx.destroying.store(true);
                              work->~delayable_work();
                              ctx.destroyed.store(true);
                          }};
    while (!ctx.destroying.load())
    {
        std::this_thread::yield();
    }
    microsal::thread::sleep_for(microsal::milliseconds{20});
    CHECK_FALSE(ctx.destroyed.load());
    ctx.release.store(true);
    destroyer.join();
    CHECK(ctx.destroyed.load());
    CHECK(ctx.calls.load() == 1U);
    CHECK(queue.flush().ok());
}

TEST_CASE("delayable_work: close reports a deferred dispatch error once after reclaiming safely")
{
    microsal::work_queue queue{nullptr, 0U};
    REQUIRE(queue.valid());
    microsal::delayable_work work{queue, +[](void*) {}};
    REQUIRE(work.valid());
    fail_submit = true;
    CHECK(work.schedule(microsal::milliseconds{0}) == microsal::error_code::overflow);
    fail_submit = false;
    CHECK(work.close() == microsal::error_code::overflow);
    CHECK_FALSE(work.valid());
    CHECK_FALSE(work.pending());
    CHECK(work.close().ok());
}

TEST_CASE("delayable_work: handled dispatch rejection does not make safe destruction fatal")
{
    microsal::work_queue queue{nullptr, 0U};
    REQUIRE(queue.valid());
    {
        microsal::delayable_work work{queue, +[](void*) {}};
        REQUIRE(work.valid());
        fail_submit = true;
        CHECK(work.schedule(microsal::milliseconds{0}) == microsal::error_code::overflow);
        fail_submit = false;
    }
    CHECK(queue.flush().ok());
}

TEST_CASE("pubsub: a receiving slot cannot be unsubscribed and recycled")
{
    microsal::osal_signal<int, 1, 2> topic;
    microsal::subscriber_id          id = microsal::invalid_subscriber_id;
    REQUIRE(topic.subscribe(id));
    receive_entered.store(false);
    release_receive.store(false);
    observe_receive.store(true);
    int         received = 0;
    bool        success  = false;
    std::thread receiver{[&] { success = topic.receive(id, received, microsal::NO_WAIT); }};
    const auto  deadline = microsal::monotonic_deadline::after(microsal::milliseconds{1000});
    while (!receive_entered.load() && !deadline.expired())
    {
        std::this_thread::yield();
    }
    CHECK(receive_entered.load());
    CHECK_FALSE(topic.unsubscribe(id));
    CHECK(topic.subscriber_count() == 1U);
    CHECK(topic.publish(42));
    release_receive.store(true);
    receiver.join();
    observe_receive.store(false);
    CHECK(success);
    CHECK(received == 42);
    CHECK(topic.unsubscribe(id));
}

TEST_CASE("C delayable work: stop failures and old expiries cannot consume a replacement arm")
{
    saved_callback = nullptr;
    osal_work_queue_handle queue{};
    REQUIRE(osal_c_work_queue_create(&queue, nullptr, 0U, 4U, "faults") == OSAL_OK);
    osal_delayable_work_handle work{};
    std::atomic<unsigned>      calls{0U};
    CHECK(osal_c_delayable_work_create(
              &work, &queue, +[](void* arg) { static_cast<std::atomic<unsigned>*>(arg)->fetch_add(1U); }, &calls,
              "faults") == OSAL_OK);
    now_ms.store(1000);
    now_ticks.store(1000U);
    REQUIRE(saved_callback != nullptr);
    clock_stub.store(true);
    CHECK(osal_c_delayable_work_schedule(&work, 100U) == OSAL_OK);
    fail_stop = true;
    CHECK(osal_c_delayable_work_reschedule(&work, 200U) == OSAL_PERMISSION_DENIED);
    CHECK(osal_c_delayable_work_cancel(&work) == OSAL_PERMISSION_DENIED);
    CHECK(osal_c_delayable_work_pending(&work) != 0);
    fail_stop = false;
    CHECK(osal_c_delayable_work_reschedule(&work, 200U) == OSAL_OK);
    now_ms.store(1100);
    now_ticks.store(1100U);
    saved_callback(saved_argument);
    CHECK(osal_c_delayable_work_scheduled(&work) != 0);
    CHECK(calls.load() == 0U);
    now_ms.store(1200);
    now_ticks.store(1200U);
    fail_submit = true;
    saved_callback(saved_argument);
    fail_submit = false;
    CHECK(osal_c_delayable_work_flush(&work, 0U) == OSAL_OVERFLOW);
    CHECK(osal_c_delayable_work_flush(&work, 0U) == OSAL_OK);
    clock_stub.store(false);
    fail_destroy        = true;
    const auto teardown = osal_c_delayable_work_destroy(&work);
    fail_destroy        = false;
    CHECK(teardown == OSAL_PERMISSION_DENIED);
    CHECK(work.timer.native != nullptr);
    CHECK(work.condvar.native != nullptr);
    CHECK(work.mutex.native != nullptr);
    CHECK(osal_c_delayable_work_schedule(&work, 1U) == OSAL_NOT_INITIALIZED);
    CHECK(osal_c_delayable_work_destroy(&work) == OSAL_OK);
    CHECK(osal_c_work_queue_destroy(&queue) == OSAL_OK);
}

TEST_CASE("C delayable work: tick deadlines preserve sub-millisecond delays and wraparound")
{
    saved_callback           = nullptr;
    microsal::tick_t started = 10U;
    SUBCASE("sub-millisecond delay") {}
    SUBCASE("tick counter wraps")
    {
        started = std::numeric_limits<microsal::tick_t>::max() - 1U;
    }

    osal_work_queue_handle queue{};
    REQUIRE(osal_c_work_queue_create(&queue, nullptr, 0U, 4U, "tick_deadline") == OSAL_OK);
    osal_delayable_work_handle work{};
    std::atomic<unsigned>      calls{0U};
    REQUIRE(osal_c_delayable_work_create(
                &work, &queue, +[](void* arg) { static_cast<std::atomic<unsigned>*>(arg)->fetch_add(1U); }, &calls,
                "tick_deadline") == OSAL_OK);
    now_ms.store(0);
    now_ticks.store(started);
    tick_period_us.store(100U);
    REQUIRE(saved_callback != nullptr);
    clock_stub.store(true);
    CHECK(osal_c_delayable_work_schedule(&work, 3U) == OSAL_OK);
    now_ticks.store(static_cast<microsal::tick_t>(started + 2U));
    saved_callback(saved_argument);
    CHECK(osal_c_delayable_work_scheduled(&work) != 0);
    CHECK(calls.load() == 0U);
    now_ticks.store(static_cast<microsal::tick_t>(started + 3U));
    saved_callback(saved_argument);
    CHECK(osal_c_work_queue_flush(&queue, OSAL_WAIT_FOREVER) == OSAL_OK);
    CHECK(osal_c_delayable_work_flush(&work, OSAL_NO_WAIT) == OSAL_OK);
    CHECK(calls.load() == 1U);
    clock_stub.store(false);
    tick_period_us.store(1000U);
    CHECK(osal_c_delayable_work_destroy(&work) == OSAL_OK);
    CHECK(osal_c_work_queue_destroy(&queue) == OSAL_OK);
}
