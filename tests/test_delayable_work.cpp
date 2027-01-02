// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file test_delayable_work.cpp
/// @brief Tests for microsal::delayable_work.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include <microsal/microsal.hpp>

#include <atomic>

static_assert(microsal::delayable_work::is_supported == microsal::delayable_work_backend<microsal::active_backend>);
static_assert(!microsal::delayable_work_backend<microsal::backend_cmsis_rtos2>);

alignas(16) static std::uint8_t dw_stack[65536];

TEST_CASE("delayable_work: construction succeeds")
{
    if constexpr (!microsal::delayable_work::is_supported)
    {
        MESSAGE("Skipped - backend cannot safely reclaim delayable-work timers");
        return;
    }

    microsal::work_queue     wq{dw_stack, sizeof(dw_stack), 8, "dw_wq"};
    microsal::delayable_work work{wq, +[](void*) {}, nullptr, "dw"};
    REQUIRE(wq.valid());
    CHECK(work.valid());
    CHECK_FALSE(work.pending());
}

TEST_CASE("delayable_work: schedule and flush executes callback")
{
    if constexpr (!microsal::delayable_work::is_supported)
    {
        MESSAGE("Skipped - backend cannot safely reclaim delayable-work timers");
        return;
    }

    microsal::work_queue wq{dw_stack, sizeof(dw_stack), 8, "dw_wq"};
    REQUIRE(wq.valid());

    static std::atomic<int> count{0};
    count.store(0);

    microsal::delayable_work work{wq, +[](void*) { count.fetch_add(1); }, nullptr, "dw"};
    REQUIRE(work.valid());

    const auto before = microsal::monotonic_clock::now();
    REQUIRE(work.schedule(microsal::milliseconds{25}).ok());
    REQUIRE(work.flush(microsal::milliseconds{2000}).ok());
    const auto after = microsal::monotonic_clock::now();

    CHECK(count.load() == 1);
    CHECK(std::chrono::duration_cast<microsal::milliseconds>(after - before).count() >= 10);
    CHECK_FALSE(work.pending());
}

TEST_CASE("delayable_work: reschedule updates an armed item")
{
    if constexpr (!microsal::delayable_work::is_supported)
    {
        MESSAGE("Skipped - backend cannot safely reclaim delayable-work timers");
        return;
    }

    microsal::work_queue wq{dw_stack, sizeof(dw_stack), 8, "dw_wq"};
    REQUIRE(wq.valid());

    static std::atomic<int> count{0};
    count.store(0);

    microsal::delayable_work work{wq, +[](void*) { count.fetch_add(1); }, nullptr, "dw"};
    REQUIRE(work.valid());

    REQUIRE(work.schedule(microsal::milliseconds{100}).ok());
    microsal::thread::sleep_for(microsal::milliseconds{20});
    REQUIRE(work.reschedule(microsal::milliseconds{20}).ok());
    REQUIRE(work.flush(microsal::milliseconds{2000}).ok());

    CHECK(count.load() == 1);
}

TEST_CASE("delayable_work: cancel prevents execution while armed")
{
    if constexpr (!microsal::delayable_work::is_supported)
    {
        MESSAGE("Skipped - backend cannot safely reclaim delayable-work timers");
        return;
    }

    microsal::work_queue wq{dw_stack, sizeof(dw_stack), 8, "dw_wq"};
    REQUIRE(wq.valid());

    static std::atomic<int> count{0};
    count.store(0);

    microsal::delayable_work work{wq, +[](void*) { count.fetch_add(1); }, nullptr, "dw"};
    REQUIRE(work.valid());

    REQUIRE(work.schedule(microsal::milliseconds{100}).ok());
    REQUIRE(work.cancel().ok());
    microsal::thread::sleep_for(microsal::milliseconds{150});
    CHECK(count.load() == 0);
    CHECK_FALSE(work.pending());
}

TEST_CASE("delayable_work: reschedule while queued or running reports would_block")
{
    if constexpr (!microsal::delayable_work::is_supported)
    {
        MESSAGE("Skipped - backend cannot safely reclaim delayable-work timers");
        return;
    }

    microsal::work_queue wq{dw_stack, sizeof(dw_stack), 8, "dw_wq"};
    REQUIRE(wq.valid());

    static microsal::semaphore gate{microsal::semaphore_type::binary, 0U};
    REQUIRE(gate.valid());

    microsal::delayable_work work{wq, +[](void*) { gate.take_for(microsal::milliseconds{2000}); }, nullptr, "dw"};
    REQUIRE(work.valid());

    REQUIRE(work.schedule(microsal::milliseconds{0}).ok());
    microsal::thread::sleep_for(microsal::milliseconds{20});
    CHECK(work.reschedule(microsal::milliseconds{10}) == microsal::error_code::would_block);

    gate.give();
    REQUIRE(work.flush(microsal::milliseconds{2000}).ok());
}

TEST_CASE("delayable_work: destruction cancels an armed callback before releasing its context")
{
    if constexpr (!microsal::delayable_work::is_supported || !microsal::timer::can_reclaim_after_start)
    {
        return;
    }
    microsal::work_queue queue{dw_stack, sizeof(dw_stack), 8U, "dw_close"};
    REQUIRE(queue.valid());
    std::atomic<unsigned> calls{0U};
    {
        microsal::delayable_work work{
            queue, +[](void* arg) { static_cast<std::atomic<unsigned>*>(arg)->fetch_add(1U); }, &calls};
        REQUIRE(work.valid());
        REQUIRE(work.schedule(microsal::milliseconds{100}).ok());
    }
    microsal::thread::sleep_for(microsal::milliseconds{150});
    CHECK(calls.load() == 0U);
}

TEST_CASE("delayable_work: close timeout retains queued context and retry drains only this item")
{
    if constexpr (!microsal::delayable_work::is_supported)
    {
        return;
    }
    microsal::work_queue queue{dw_stack, sizeof(dw_stack), 8U, "dw_close"};
    REQUIRE(queue.valid());
    struct context
    {
        microsal::semaphore   entered{microsal::semaphore_type::binary, 0U};
        microsal::semaphore   release{microsal::semaphore_type::binary, 0U};
        microsal::semaphore   unrelated_entered{microsal::semaphore_type::binary, 0U};
        microsal::semaphore   unrelated_release{microsal::semaphore_type::binary, 0U};
        std::atomic<unsigned> calls{0U};
    } ctx;
    REQUIRE(ctx.entered.valid());
    REQUIRE(ctx.release.valid());
    REQUIRE(ctx.unrelated_entered.valid());
    REQUIRE(ctx.unrelated_release.valid());
    REQUIRE(queue
                .submit(
                    +[](void* arg)
                    {
                        auto& state = *static_cast<context*>(arg);
                        state.entered.give();
                        (void)state.release.take_for(microsal::milliseconds{2000});
                    },
                    &ctx)
                .ok());
    REQUIRE(ctx.entered.take_for(microsal::milliseconds{1000}));
    microsal::delayable_work work{queue, +[](void* arg) { static_cast<context*>(arg)->calls.fetch_add(1U); }, &ctx};
    REQUIRE(work.valid());
    REQUIRE(work.schedule(microsal::milliseconds{0}).ok());
    REQUIRE(queue
                .submit(
                    +[](void* arg)
                    {
                        auto& state = *static_cast<context*>(arg);
                        state.unrelated_entered.give();
                        (void)state.unrelated_release.take_for(microsal::milliseconds{2000});
                    },
                    &ctx)
                .ok());
    CHECK(work.close(microsal::milliseconds{0}) == microsal::error_code::timeout);
    CHECK_FALSE(work.valid());
    CHECK(work.pending());
    CHECK(work.schedule(microsal::milliseconds{0}) == microsal::error_code::not_initialized);
    ctx.release.give();
    CHECK(ctx.unrelated_entered.take_for(microsal::milliseconds{1000}));
    CHECK(work.close(microsal::milliseconds{0}).ok());
    CHECK_FALSE(work.pending());
    CHECK(ctx.calls.load() == 1U);
    CHECK(work.close().ok());
    CHECK(queue.valid());
    ctx.unrelated_release.give();
    CHECK(queue.flush().ok());
}
