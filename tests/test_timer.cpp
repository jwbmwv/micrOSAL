// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file test_timer.cpp
/// @brief Tests for microsal::timer.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include <microsal/microsal.hpp>
#include <atomic>

#if defined(OSAL_TEST_TIMER_FAULT_INJECTION)
#include <poll.h>

namespace
{
struct timer_poll_race_state
{
    microsal::timer*    timer{nullptr};
    microsal::semaphore stopped{microsal::semaphore_type::binary, 0U};
    std::atomic<bool>   stop_succeeded{false};
};

std::atomic<timer_poll_race_state*> timer_poll_race{nullptr};
}  // namespace

extern "C" int osal_test_real_poll(pollfd* fds, nfds_t count, int timeout) asm("__real_poll");
extern "C" int osal_test_wrap_poll(pollfd* fds, nfds_t count, int timeout) asm("__wrap_poll");

extern "C" int osal_test_wrap_poll(pollfd* fds, nfds_t count, int timeout)
{
    const int ready = osal_test_real_poll(fds, count, timeout);
    if (ready > 0 && count == 2U && (fds[0].revents & POLLIN) != 0)
    {
        auto* const state = timer_poll_race.exchange(nullptr);
        if (state != nullptr)
        {
            state->stop_succeeded.store(state->timer->stop().ok());
            state->stopped.give();
        }
    }
    return ready;
}
#endif

static_assert(microsal::timer::is_supported == microsal::active_capabilities::has_timer);

static std::atomic<std::uint32_t> g_timer_count{0U};

static void timer_callback(void* /*arg*/)
{
    g_timer_count.fetch_add(1U);
}

#if defined(OSAL_BACKEND_LINUX) || defined(OSAL_BACKEND_POSIX) || defined(OSAL_BACKEND_RTEMS) || \
    defined(OSAL_BACKEND_INTEGRITY)
struct timer_self_destroy_state
{
    std::atomic<microsal::timer*> timer{nullptr};
    std::atomic<std::uint32_t>    callback_count{0U};
};

static void destroy_timer_from_callback(void* arg)
{
    auto* const state = static_cast<timer_self_destroy_state*>(arg);
    state->callback_count.fetch_add(1U);
    delete state->timer.exchange(nullptr);
}
#endif

TEST_CASE("timer: construction succeeds")
{
    if constexpr (!microsal::active_capabilities::has_timer)
    {
        MESSAGE("Skipped — backend does not support timers");
        return;
    }

    microsal::timer t{timer_callback, nullptr, microsal::milliseconds{100}};
    CHECK(t.valid());
}

TEST_CASE("timer: one-shot fires once")
{
    if constexpr (!microsal::active_capabilities::has_timer)
    {
        MESSAGE("Skipped — backend does not support timers");
        return;
    }

    g_timer_count.store(0U);
    microsal::timer t{timer_callback, nullptr, microsal::milliseconds{30}, microsal::timer_mode::one_shot};
    REQUIRE(t.valid());

    REQUIRE(t.start().ok());
    microsal::thread::sleep_for(microsal::milliseconds{200});
    REQUIRE(t.stop().ok());

    CHECK(g_timer_count.load() == 1U);
}

TEST_CASE("timer: periodic fires multiple times")
{
    if constexpr (!microsal::active_capabilities::has_timer)
    {
        MESSAGE("Skipped — backend does not support timers");
        return;
    }

    g_timer_count.store(0U);
    microsal::timer t{timer_callback, nullptr, microsal::milliseconds{25}, microsal::timer_mode::periodic};
    REQUIRE(t.valid());

    REQUIRE(t.start().ok());
    microsal::thread::sleep_for(microsal::milliseconds{200});
    REQUIRE(t.stop().ok());

    // With 25 ms period over 200 ms, expect at least 4 fires (allow scheduling slack).
    CHECK(g_timer_count.load() >= 4U);
}

TEST_CASE("timer: is_active reflects state")
{
    if constexpr (!microsal::active_capabilities::has_timer)
    {
        MESSAGE("Skipped — backend does not support timers");
        return;
    }

    g_timer_count.store(0U);
    microsal::timer t{timer_callback, nullptr, microsal::milliseconds{500}, microsal::timer_mode::one_shot};
    REQUIRE(t.valid());

    CHECK_FALSE(t.is_active());
    REQUIRE(t.start().ok());
    CHECK(t.is_active());
    REQUIRE(t.stop().ok());
    CHECK_FALSE(t.is_active());
}

#if defined(OSAL_TEST_TIMER_FAULT_INJECTION)
TEST_CASE("timer: stop after poll readiness does not block destruction")
{
    timer_poll_race_state state{};
    REQUIRE(state.stopped.valid());
    g_timer_count.store(0U);

    {
        microsal::timer timer{timer_callback, nullptr, microsal::milliseconds{1}};
        REQUIRE(timer.valid());

        state.timer = &timer;
        timer_poll_race.store(&state);
        const auto started = timer.start();
        const bool stopped = started.ok() && state.stopped.take_for(microsal::milliseconds{2000});
        timer_poll_race.store(nullptr);

        REQUIRE(started.ok());
        REQUIRE(stopped);
        REQUIRE(state.stop_succeeded.load());
    }

    CHECK(g_timer_count.load() == 0U);
}
#endif

TEST_CASE("timer: set_period changes interval")
{
    if constexpr (!microsal::active_capabilities::has_timer)
    {
        MESSAGE("Skipped — backend does not support timers");
        return;
    }

    g_timer_count.store(0U);
    microsal::timer t{timer_callback, nullptr, microsal::milliseconds{1000}, microsal::timer_mode::periodic};
    REQUIRE(t.valid());

    // Change to a shorter period before starting.
    REQUIRE(t.set_period(microsal::milliseconds{25}).ok());
    REQUIRE(t.start().ok());
    microsal::thread::sleep_for(microsal::milliseconds{200});
    REQUIRE(t.stop().ok());

    CHECK(g_timer_count.load() >= 4U);
}

TEST_CASE("timer: callback receives arg")
{
    if constexpr (!microsal::active_capabilities::has_timer)
    {
        MESSAGE("Skipped — backend does not support timers");
        return;
    }

    std::atomic<std::uint32_t> value{0U};

    auto cb = [](void* arg) { static_cast<std::atomic<std::uint32_t>*>(arg)->store(0xCAFEU); };

    microsal::timer t{cb, &value, microsal::milliseconds{20}, microsal::timer_mode::one_shot};
    REQUIRE(t.valid());

    REQUIRE(t.start().ok());
    microsal::thread::sleep_for(microsal::milliseconds{200});

    CHECK(value.load() == 0xCAFEU);
}

#if defined(OSAL_BACKEND_LINUX) || defined(OSAL_BACKEND_POSIX) || defined(OSAL_BACKEND_RTEMS) || \
    defined(OSAL_BACKEND_INTEGRITY)
TEST_CASE("timer: callback can destroy its own timer")
{
    timer_self_destroy_state state{};
    auto* const timer = new microsal::timer{destroy_timer_from_callback, &state, microsal::milliseconds{20}};
    REQUIRE(timer->valid());

    state.timer.store(timer);
    REQUIRE(timer->start().ok());
    microsal::thread::sleep_for(microsal::milliseconds{200});

    delete state.timer.exchange(nullptr);
    CHECK(state.callback_count.load() == 1U);
}
#endif

// ---------------------------------------------------------------------------
// Config-based construction (FLASH placement)
// ---------------------------------------------------------------------------

static std::atomic<std::uint32_t> g_config_timer_count{0U};

static void config_timer_callback(void* /*arg*/)
{
    g_config_timer_count.fetch_add(1U);
}

TEST_CASE("timer: config construction — one-shot")
{
    if constexpr (!microsal::active_capabilities::has_timer)
    {
        MESSAGE("Skipped — backend does not support timers");
        return;
    }

    g_config_timer_count.store(0U);
    const microsal::timer_config cfg{config_timer_callback, nullptr, microsal::milliseconds{30},
                                     microsal::timer_mode::one_shot, "cfg_os"};
    microsal::timer              t{cfg};
    REQUIRE(t.valid());

    REQUIRE(t.start().ok());
    microsal::thread::sleep_for(microsal::milliseconds{200});
    REQUIRE(t.stop().ok());

    CHECK(g_config_timer_count.load() == 1U);
}

TEST_CASE("timer: config construction — periodic")
{
    if constexpr (!microsal::active_capabilities::has_timer)
    {
        MESSAGE("Skipped — backend does not support timers");
        return;
    }

    g_config_timer_count.store(0U);
    const microsal::timer_config cfg{config_timer_callback, nullptr, microsal::milliseconds{25},
                                     microsal::timer_mode::periodic, "cfg_per"};
    microsal::timer              t{cfg};
    REQUIRE(t.valid());

    REQUIRE(t.start().ok());
    microsal::thread::sleep_for(microsal::milliseconds{200});
    REQUIRE(t.stop().ok());

    CHECK(g_config_timer_count.load() >= 4U);
}
