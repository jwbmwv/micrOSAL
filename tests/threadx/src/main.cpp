// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest/doctest.h>
#include <microsal/microsal.hpp>
#include <tx_api.h>

#include "../../portable_feature_checks.hpp"

#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <optional>

namespace
{
TX_THREAD runner;
alignas(16) std::array<std::byte, 65536> runner_stack{};
alignas(16) std::array<std::byte, 65536> worker_stack{};
alignas(16) std::array<std::byte, 65536> closer_stack{};
int    test_argc = 0;
char** test_argv = nullptr;

void run_tests(ULONG)
{
    doctest::Context context{test_argc, test_argv};
    std::exit(context.run());
}

void join_completed(microsal::thread& worker, microsal::semaphore& completed)
{
    const auto status = completed.checked_take(microsal::milliseconds{2000});
    CHECK(status.ok());
    if (!status.ok())
    {
        std::fprintf(stderr, "ThreadX worker did not complete; refusing to reclaim its live callback context\n");
        std::_Exit(2);
    }
    const auto joined = worker.join();
    CHECK(joined.ok());
    if (!joined.ok())
    {
        std::fprintf(stderr, "ThreadX worker cleanup failed\n");
        std::_Exit(2);
    }
}
}  // namespace

extern "C" void tx_application_define(void*)
{
    const auto status = tx_thread_create(&runner, const_cast<CHAR*>("tests"), run_tests, 0U, runner_stack.data(),
                                         runner_stack.size(), 16U, 16U, TX_NO_TIME_SLICE, TX_AUTO_START);
    if (status != TX_SUCCESS)
    {
        std::fprintf(stderr, "ThreadX test runner creation failed: %u\n", status);
        std::exit(2);
    }
}

int main(int argc, char** argv)
{
    test_argc = argc;
    test_argv = argv;
    tx_kernel_enter();
    return 2;
}

TEST_CASE("ThreadX SDK: polling, finite expiry and recovery")
{
    osal_test::verify_queue_and_semaphore_contracts([](bool ok, const char* message)
                                                    { CHECK_MESSAGE(ok, doctest::String{message}); });
}

TEST_CASE("ThreadX SDK: configured native queue word limit")
{
#if defined(OSAL_TX_MAX_QUEUE_WORDS)
    constexpr std::size_t words = OSAL_TX_MAX_QUEUE_WORDS;
#else
    constexpr std::size_t words = 256U;
#endif
    std::array<ULONG, words + 1U>           storage{};
    microsal::active_traits::queue_handle_t handle{};
    CHECK(osal_queue_create(&handle, storage.data(), sizeof(ULONG), words + 1U) ==
          microsal::error_code::out_of_resources);
    REQUIRE(osal_queue_create(&handle, storage.data(), sizeof(ULONG), words).ok());
    CHECK(osal_queue_destroy(&handle).ok());
}

TEST_CASE("ThreadX SDK: bounded queue copies exact bytes without consuming unsupported peek")
{
    microsal::queue<std::array<std::uint8_t, 3>, 2> queue;
    REQUIRE(queue.valid());
    const std::array<std::uint8_t, 3> message{0x12U, 0x34U, 0x56U};
    REQUIRE(queue.try_send(message));
    REQUIRE(queue.try_send(message));
    CHECK_FALSE(queue.try_send(message));
    struct guarded
    {
        std::array<std::uint8_t, 3> value{};
        std::uint8_t                guard = 0xA5U;
    } received;
    CHECK_FALSE(queue.peek(received.value));
    CHECK(queue.count() == 2U);
    CHECK(queue.try_receive(received.value));
    CHECK(received.value == message);
    CHECK(received.guard == 0xA5U);
    CHECK(queue.count() == 1U);
    CHECK(queue.close().ok());
}

TEST_CASE("ThreadX SDK: bounded semaphore and mutex lifecycle")
{
    microsal::semaphore semaphore{microsal::semaphore_type::binary, 0U};
    REQUIRE(semaphore.valid());
    CHECK_FALSE(semaphore.checked_take(microsal::milliseconds{0}).ok());
    CHECK(semaphore.checked_give().ok());
    CHECK_FALSE(semaphore.checked_give().ok());
    CHECK(semaphore.checked_take(microsal::milliseconds{0}).ok());
    CHECK(semaphore.close().ok());
    CHECK(semaphore.close().ok());

    microsal::mutex mutex;
    REQUIRE(mutex.valid());
    CHECK(mutex.checked_lock().ok());
    CHECK(mutex.checked_unlock().ok());
    CHECK(mutex.close().ok());
}

TEST_CASE("ThreadX SDK: native thread receives its full pointer context and pool slots are reusable")
{
    struct context
    {
        microsal::semaphore   finished{microsal::semaphore_type::binary, 0U};
        std::atomic<unsigned> calls{0U};
    } ctx;
    REQUIRE(ctx.finished.valid());
    for (unsigned i = 0U; i < 16U; ++i)
    {
        microsal::thread        worker;
        microsal::thread_config config{};
        config.entry = +[](void* arg)
        {
            auto& state = *static_cast<context*>(arg);
            state.calls.fetch_add(1U);
            (void)state.finished.checked_give();
        };
        config.arg         = &ctx;
        config.stack       = worker_stack.data();
        config.stack_bytes = worker_stack.size();
        config.priority    = microsal::PRIORITY_NORMAL;
        REQUIRE(worker.create(config).ok());
        REQUIRE(ctx.finished.checked_take(microsal::milliseconds{1000}).ok());
        CHECK(worker.join().ok());
    }
    CHECK(ctx.calls.load() == 16U);
}

TEST_CASE("ThreadX SDK: stop callbacks execute and unregister under the native scheduler")
{
    microsal::stop_source source;
    REQUIRE(source.valid());
    unsigned calls = 0U;
    {
        microsal::stop_callback removed{source.get_token(), [](void* arg) noexcept { ++*static_cast<unsigned*>(arg); },
                                        &calls};
        REQUIRE(removed.status().ok());
        CHECK(removed.close(microsal::milliseconds{0}).ok());
    }
    microsal::stop_callback callback{source.get_token(), [](void* arg) noexcept { ++*static_cast<unsigned*>(arg); },
                                     &calls};
    REQUIRE(callback.status().ok());
    CHECK(source.request_stop());
    CHECK(calls == 1U);
    CHECK(callback.close().ok());
}

TEST_CASE("ThreadX SDK: cross-task readiness and cancellation wake native waiters")
{
    bool cancel = false;
    SUBCASE("readiness") {}
    SUBCASE("cancellation")
    {
        cancel = true;
    }
    for (unsigned repeat = 0U; repeat < 10U; ++repeat)
    {
        microsal::wait_signal signal;
        microsal::stop_source source;
        microsal::semaphore   entered{microsal::semaphore_type::binary, 0U};
        REQUIRE(signal.status().ok());
        REQUIRE(source.valid());
        REQUIRE(entered.valid());
        struct context
        {
            osal_test::wake_context wake;
            microsal::semaphore     completed{microsal::semaphore_type::binary, 0U};
        } ctx{{signal, entered, cancel ? source.get_token() : microsal::stop_token{}}};
        REQUIRE(ctx.completed.valid());
        microsal::thread        worker;
        microsal::thread_config config{};
        config.entry = +[](void* arg)
        {
            auto& state = *static_cast<context*>(arg);
            osal_test::wait_worker(&state.wake);
            (void)state.completed.checked_give();
        };
        config.arg         = &ctx;
        config.stack       = worker_stack.data();
        config.stack_bytes = worker_stack.size();
        REQUIRE(worker.create(config).ok());
        CHECK(entered.checked_take(microsal::milliseconds{1000}).ok());
        if (cancel)
        {
            bool first = false;
            CHECK(source.request_stop(first).ok());
            CHECK(first);
        }
        else
        {
            ctx.wake.ready.store(true, std::memory_order_release);
            CHECK(signal.notify().ok());
        }
        join_completed(worker, ctx.completed);
        CHECK(ctx.wake.announced.load() == microsal::error_code::ok);
        CHECK(ctx.wake.status.load() == (cancel ? microsal::error_code::cancelled : microsal::error_code::ok));
        CHECK(signal.status().ok());
        CHECK(source.status().ok());
    }
}

TEST_CASE("ThreadX SDK: callback close times out and releases source metadata while waiting")
{
    microsal::stop_source source;
    REQUIRE(source.valid());
    struct context
    {
        microsal::stop_source&            source;
        microsal::stop_callback*          callback = nullptr;
        microsal::semaphore               entered{microsal::semaphore_type::binary, 0U};
        microsal::semaphore               release{microsal::semaphore_type::binary, 0U};
        microsal::semaphore               requested{microsal::semaphore_type::binary, 0U};
        microsal::semaphore               closing{microsal::semaphore_type::binary, 0U};
        microsal::semaphore               closed{microsal::semaphore_type::binary, 0U};
        std::atomic<microsal::error_code> announced{microsal::error_code::not_initialized};
        std::atomic<microsal::error_code> released{microsal::error_code::not_initialized};
        std::atomic<microsal::error_code> requested_status{microsal::error_code::not_initialized};
        std::atomic<microsal::error_code> close_status{microsal::error_code::not_initialized};
        std::atomic<bool>                 first{false};
    } ctx{source};
    REQUIRE(ctx.entered.valid());
    REQUIRE(ctx.release.valid());
    REQUIRE(ctx.requested.valid());
    REQUIRE(ctx.closing.valid());
    REQUIRE(ctx.closed.valid());
    microsal::stop_callback callback{source.get_token(),
                                     [](void* arg) noexcept
                                     {
                                         auto& state = *static_cast<context*>(arg);
                                         state.announced.store(state.entered.checked_give().code());
                                         // Deliberately pause the executor to exercise concurrent unregister, not
                                         // production callback policy.
                                         state.released.store(
                                             state.release.checked_take(microsal::milliseconds{1000}).code());
                                     },
                                     &ctx};
    REQUIRE(callback.status().ok());
    ctx.callback = &callback;
    microsal::thread        requester;
    microsal::thread_config config{};
    config.entry = +[](void* arg)
    {
        auto& state = *static_cast<context*>(arg);
        bool  first = false;
        state.requested_status.store(state.source.request_stop(first).code());
        state.first.store(first);
        (void)state.requested.checked_give();
    };
    config.arg         = &ctx;
    config.stack       = worker_stack.data();
    config.stack_bytes = worker_stack.size();
    REQUIRE(requester.create(config).ok());
    CHECK(ctx.entered.checked_take(microsal::milliseconds{1000}).ok());
    CHECK(callback.close(microsal::milliseconds{0}) == microsal::error_code::timeout);

    microsal::thread closer;
    config.entry = +[](void* arg)
    {
        auto& state = *static_cast<context*>(arg);
        (void)state.closing.checked_give();
        state.close_status.store(state.callback->close().code());
        (void)state.closed.checked_give();
    };
    config.stack       = closer_stack.data();
    config.stack_bytes = closer_stack.size();
    const auto created = closer.create(config);
    CHECK(created.ok());
    if (created.ok())
    {
        CHECK(ctx.closing.checked_take(microsal::milliseconds{1000}).ok());
        CHECK(ctx.close_status.load() == microsal::error_code::not_initialized);
        bool first = true;
        CHECK(source.request_stop(first).ok());
        CHECK_FALSE(first);
    }
    CHECK(ctx.release.checked_give().ok());
    join_completed(requester, ctx.requested);
    if (created.ok())
    {
        join_completed(closer, ctx.closed);
        CHECK(ctx.close_status.load() == microsal::error_code::ok);
    }
    CHECK(callback.close(microsal::milliseconds{0}).ok());
    CHECK(ctx.announced.load() == microsal::error_code::ok);
    CHECK(ctx.released.load() == microsal::error_code::ok);
    CHECK(ctx.requested_status.load() == microsal::error_code::ok);
    CHECK(ctx.first.load());
    CHECK(source.status().ok());
}

TEST_CASE("ThreadX SDK: finite semaphore and contended mutex waits expire in native ticks")
{
    const microsal::milliseconds timeout{30};
    microsal::semaphore          semaphore{microsal::semaphore_type::binary, 0U};
    REQUIRE(semaphore.valid());
    const auto started = osal_clock_ticks();
    CHECK(semaphore.checked_take(timeout) == microsal::error_code::timeout);
    CHECK(static_cast<microsal::tick_t>(osal_clock_ticks() - started) >= microsal::clock_utils::ms_to_ticks(timeout));
    CHECK(semaphore.checked_give().ok());
    CHECK(semaphore.checked_take(microsal::milliseconds{0}).ok());

    struct context
    {
        microsal::mutex                   mutex;
        microsal::semaphore               completed{microsal::semaphore_type::binary, 0U};
        std::atomic<microsal::error_code> poll{microsal::error_code::not_initialized};
        std::atomic<microsal::error_code> status{microsal::error_code::not_initialized};
        std::atomic<microsal::tick_t>     elapsed{0U};
    } ctx;
    REQUIRE(ctx.mutex.valid());
    REQUIRE(ctx.completed.valid());
    REQUIRE(ctx.mutex.checked_lock().ok());
    microsal::thread        worker;
    microsal::thread_config config{};
    config.entry = +[](void* arg)
    {
        auto& state = *static_cast<context*>(arg);
        state.poll.store(state.mutex.checked_lock(microsal::milliseconds{0}).code());
        const auto before = osal_clock_ticks();
        const auto status = state.mutex.checked_lock(microsal::milliseconds{30});
        state.elapsed.store(static_cast<microsal::tick_t>(osal_clock_ticks() - before));
        state.status.store(status.code());
        if (status.ok())
        {
            (void)state.mutex.checked_unlock();
        }
        (void)state.completed.checked_give();
    };
    config.arg         = &ctx;
    config.stack       = worker_stack.data();
    config.stack_bytes = worker_stack.size();
    const auto created = worker.create(config);
    CHECK(created.ok());
    if (created.ok())
    {
        join_completed(worker, ctx.completed);
        CHECK(ctx.poll.load() == microsal::error_code::would_block);
        CHECK(ctx.status.load() == microsal::error_code::timeout);
        CHECK(ctx.elapsed.load() >= microsal::clock_utils::ms_to_ticks(timeout));
    }
    CHECK(ctx.mutex.checked_unlock().ok());
    CHECK(ctx.mutex.checked_lock(microsal::milliseconds{0}).ok());
    CHECK(ctx.mutex.checked_unlock().ok());
}

TEST_CASE("ThreadX SDK: semaphore exhaustion preserves live objects and released slots recover")
{
    std::array<std::optional<microsal::semaphore>, 32> pool;
    std::size_t                                        created = 0U;
    for (; created < pool.size(); ++created)
    {
        auto& semaphore = pool[created].emplace(microsal::semaphore_type::binary, 0U);
        if (!semaphore.valid())
        {
            CHECK(semaphore.initialization_status() == microsal::error_code::out_of_resources);
            break;
        }
    }
    REQUIRE(created > 0U);
    REQUIRE(created < pool.size());
    {
        microsal::stop_source exhausted;
        CHECK(exhausted.initialization_status() == microsal::error_code::out_of_resources);
        CHECK_FALSE(exhausted.valid());
    }
    auto& first = pool[0];
    if (!first.has_value())
    {
        FAIL("The first semaphore slot must remain constructed after exhaustion");
        return;
    }
    CHECK(first->checked_give().ok());
    CHECK(first->checked_take(microsal::milliseconds{0}).ok());
    first.reset();
    auto& replacement = first.emplace(microsal::semaphore_type::binary, 1U);
    CHECK(replacement.valid());
    CHECK(replacement.checked_take(microsal::milliseconds{0}).ok());
}

TEST_CASE("ThreadX SDK: timer generations survive reuse and callback close")
{
    static_assert(microsal::timer::can_reclaim_after_start);
    struct state
    {
        microsal::active_traits::timer_handle_t timer{};
        std::atomic<bool>                       rejected{};
    } ctx;
    for (unsigned i = 0; i < 64U; ++i)
    {
        ctx.rejected = false;
        REQUIRE(osal_timer_create(
                    &ctx.timer, "reuse",
                    [](void* arg)
                    {
                        auto& self    = *static_cast<state*>(arg);
                        self.rejected = osal_timer_destroy(&self.timer) == microsal::error_code::would_block;
                    },
                    &ctx, 1U, i % 2U == 0U)
                    .ok());
        REQUIRE(osal_timer_start(&ctx.timer).ok());
        if (i < 2U)
        {
            microsal::thread::sleep_for(microsal::milliseconds{50});
            CHECK(ctx.rejected.load());
        }
        REQUIRE(osal_timer_destroy(&ctx.timer).ok());
        CHECK(ctx.timer.native == nullptr);
    }
}

TEST_CASE("shutdown drains accepted work before returning")
{
    std::atomic<unsigned> finished{};
    microsal::work_queue  queue{worker_stack.data(), worker_stack.size(), 4, "drain"};
    REQUIRE(queue.valid());
    for (unsigned i = 0; i < 3; ++i)
    {
        REQUIRE(queue
                    .submit(
                        [](void* arg)
                        {
                            microsal::thread::sleep_for(microsal::milliseconds{20});
                            ++*static_cast<std::atomic<unsigned>*>(arg);
                        },
                        &finished)
                    .ok());
    }
    REQUIRE(queue.shutdown().ok());
    CHECK(finished.load() == 3U);
}

TEST_CASE("ThreadX join waits for a sleeping entry to return")
{
    std::atomic<bool>       finished{};
    microsal::thread        worker;
    microsal::thread_config config{};
    config.entry = [](void* arg)
    {
        microsal::thread::sleep_for(microsal::milliseconds{20});
        static_cast<std::atomic<bool>*>(arg)->store(true);
    };
    config.arg         = &finished;
    config.stack       = worker_stack.data();
    config.stack_bytes = worker_stack.size();
    config.priority    = microsal::PRIORITY_NORMAL;
    REQUIRE(worker.create(config).ok());
    REQUIRE(worker.join().ok());
    CHECK(finished.load());
}
#include "../../lifecycle_checks.hpp"

TEST_CASE("ThreadX SDK: stale expiration cannot dispatch a replacement timer")
{
    microsal::active_traits::timer_handle_t timer{};
    unsigned                                calls{};
    auto                                    count = +[](void* arg) { ++*static_cast<unsigned*>(arg); };
    REQUIRE(osal_timer_create(&timer, "old", count, &calls, 1U, false).ok());
    auto*      native   = static_cast<TX_TIMER*>(timer.native);
    const auto dispatch = native->tx_timer_internal.tx_timer_internal_timeout_function;
    const auto token    = native->tx_timer_internal.tx_timer_internal_timeout_param;
    REQUIRE(osal_timer_destroy(&timer).ok());
    REQUIRE(osal_timer_create(&timer, "new", count, &calls, 1U, false).ok());
    REQUIRE(timer.native == native);
    dispatch(token);
    CHECK(calls == 0U);
    REQUIRE(osal_timer_destroy(&timer).ok());
}

TEST_CASE("ThreadX SDK: delayed work dispatches and releases its timer")
{
    microsal::semaphore  done{microsal::semaphore_type::binary, 0U};
    microsal::work_queue queue{worker_stack.data(), worker_stack.size(), 4, "delayed"};
    REQUIRE(queue.valid());
    microsal::delayable_work work{queue, [](void* arg)
                                  { (void)static_cast<microsal::semaphore*>(arg)->checked_give(); }, &done, "delay"};
    REQUIRE(work.schedule(microsal::milliseconds{20}).ok());
    REQUIRE(done.checked_take(microsal::milliseconds{1000}).ok());
    REQUIRE(work.close().ok());
    REQUIRE(queue.shutdown().ok());
}

// Keep last: moves the kernel clock forward to just before its 32-bit wrap.
TEST_CASE("ThreadX SDK: monotonic clock continues across the tx_time_get() wrap")
{
    std::int64_t last = osal_clock_monotonic_ms();
    tx_time_set(0xFFFF'FFFFUL - 20UL);
    for (int i = 0; i < 200 && tx_time_get() >= 0x8000'0000UL; ++i)
    {
        const std::int64_t now = osal_clock_monotonic_ms();
        CHECK(now >= last);
        last = now;
        tx_thread_sleep(1);
    }
    REQUIRE(tx_time_get() < 0x8000'0000UL);
    const std::int64_t after = osal_clock_monotonic_ms();
    CHECK(after >= last);
    CHECK(after >= static_cast<std::int64_t>((1ULL << 32U) * 1000U / TX_TIMER_TICKS_PER_SECOND));
}
