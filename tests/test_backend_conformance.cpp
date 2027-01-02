// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include <microsal/microsal.hpp>
#include "../src/common/backend_timeout_adapter.hpp"
#include "../src/common/priority_mapping.hpp"
#include "../src/common/tick_extender.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <limits>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

TEST_CASE("backend conformance: bounded semaphore rejects excess tokens")
{
    for (const unsigned maximum : {1U, 3U})
    {
        microsal::active_traits::semaphore_handle_t sem{};
        REQUIRE(osal_semaphore_create(&sem, 0U, maximum).ok());
        for (unsigned i = 0; i < maximum; ++i)
        {
            CHECK(osal_semaphore_give(&sem).ok());
        }
        CHECK(osal_semaphore_give(&sem) == microsal::error_code::overflow);
        CHECK(osal_semaphore_give_isr(&sem) == microsal::error_code::overflow);
        for (unsigned i = 0; i < maximum; ++i)
        {
            CHECK(osal_semaphore_try_take(&sem).ok());
        }
        CHECK_FALSE(osal_semaphore_try_take(&sem).ok());
        CHECK(osal_semaphore_give(&sem).ok());
        CHECK(osal_semaphore_try_take(&sem).ok());
        CHECK(osal_semaphore_destroy(&sem).ok());
    }
}

TEST_CASE("backend conformance: large destination receives tiny message in task and ISR")
{
    microsal::active_traits::message_buffer_handle_t handle{};
    std::array<std::uint8_t, 32>                     ring{};
    std::array<std::uint8_t, 65536>                  destination{};
    const std::uint8_t                               message = 0x63;
    REQUIRE(osal_message_buffer_create(&handle, ring.data(), ring.size()).ok());
    REQUIRE(osal_message_buffer_send(&handle, &message, 1, microsal::NO_WAIT).ok());
    CHECK(osal_message_buffer_receive(&handle, destination.data(), destination.size(), microsal::NO_WAIT) == 1U);
    CHECK(destination[0] == message);
    CHECK(destination[1] == 0U);
    REQUIRE(osal_message_buffer_send(&handle, &message, 1, microsal::NO_WAIT).ok());
    CHECK(osal_message_buffer_receive_isr(&handle, destination.data(), destination.size()) == 1U);
    CHECK(destination[0] == message);
    CHECK(destination[1] == 0U);
    CHECK(osal_message_buffer_destroy(&handle).ok());
}

TEST_CASE("backend conformance: concurrent gives cannot exceed the semaphore cap")
{
    microsal::active_traits::semaphore_handle_t sem{};
    REQUIRE(osal_semaphore_create(&sem, 0U, 3U).ok());
    std::atomic<unsigned>      accepted{0};
    std::array<std::thread, 8> givers;
    for (auto& giver : givers)
    {
        giver = std::thread(
            [&]
            {
                for (unsigned i = 0; i < 100; ++i)
                {
                    if (osal_semaphore_give(&sem).ok())
                    {
                        accepted.fetch_add(1);
                    }
                }
            });
    }
    for (auto& giver : givers)
    {
        giver.join();
    }
    CHECK(accepted.load() == 3U);
    unsigned taken = 0;
    while (osal_semaphore_try_take(&sem).ok())
    {
        ++taken;
    }
    CHECK(taken == 3U);
    CHECK(osal_semaphore_destroy(&sem).ok());
}

TEST_CASE("backend conformance: queue preserves single byte payload")
{
    microsal::active_traits::queue_handle_t queue{};
    std::array<std::uint8_t, 2>             storage{};
    std::uint8_t                            input = 42;
    std::array<std::uint8_t, 3>             output{0, 0xA5, 0x5A};
    REQUIRE(osal_queue_create(&queue, storage.data(), 1, 2).ok());
    REQUIRE(osal_queue_send(&queue, &input, microsal::NO_WAIT).ok());
    REQUIRE(osal_queue_receive(&queue, output.data(), microsal::NO_WAIT).ok());
    CHECK(output[0] == input);
    CHECK(output[1] == 0xA5);
    CHECK(output[2] == 0x5A);
    CHECK(osal_queue_destroy(&queue).ok());
}

TEST_CASE("backend conformance: rwlock finite waits last at least the requested interval")
{
    microsal::active_traits::rwlock_handle_t lock{};
    REQUIRE(osal_rwlock_create(&lock).ok());
    REQUIRE(osal_rwlock_write_lock(&lock, microsal::WAIT_FOREVER).ok());
    for (const bool reader : {true, false})
    {
        microsal::result                    result{};
        std::chrono::steady_clock::duration elapsed{};
        std::thread                         waiter(
            [&]
            {
                const auto start = std::chrono::steady_clock::now();
                result = reader ? osal_rwlock_read_lock(&lock, 30) : osal_rwlock_write_lock(&lock, 30);
                elapsed = std::chrono::steady_clock::now() - start;
                if (result.ok())
                {
                    if (reader)
                    {
                        osal_rwlock_read_unlock(&lock);
                    }
                    else
                    {
                        osal_rwlock_write_unlock(&lock);
                    }
                }
            });
        waiter.join();
        CHECK(result == microsal::error_code::timeout);
        CHECK(elapsed >= 30ms);
    }
    CHECK(osal_rwlock_write_unlock(&lock).ok());
    CHECK(osal_rwlock_destroy(&lock).ok());
}

TEST_CASE("backend conformance: finite join uses the native deadline clock")
{
    microsal::active_traits::thread_handle_t thread{};
    REQUIRE(osal_thread_create(
                &thread, [](void*) { std::this_thread::sleep_for(120ms); }, nullptr, microsal::PRIORITY_NORMAL,
                microsal::AFFINITY_ANY, nullptr, 0, "join-test")
                .ok());
    const auto poll_start = std::chrono::steady_clock::now();
    CHECK_FALSE(osal_thread_join(&thread, microsal::NO_WAIT).ok());
    CHECK(std::chrono::steady_clock::now() - poll_start < 100ms);
    const auto start  = std::chrono::steady_clock::now();
    const auto result = osal_thread_join(&thread, 30);
    CHECK(result == microsal::error_code::timeout);
    CHECK(std::chrono::steady_clock::now() - start >= 30ms);
    REQUIRE(thread.native != nullptr);
    CHECK(osal_thread_join(&thread, microsal::WAIT_FOREVER).ok());
}

TEST_CASE("backend conformance: empty semaphore and queue timed waits do not expire early")
{
    microsal::active_traits::semaphore_handle_t sem{};
    REQUIRE(osal_semaphore_create(&sem, 0U, 1U).ok());
    auto start = std::chrono::steady_clock::now();
    CHECK(osal_semaphore_take(&sem, 30) == microsal::error_code::timeout);
    CHECK(std::chrono::steady_clock::now() - start >= 30ms);
    CHECK(osal_semaphore_destroy(&sem).ok());

    microsal::active_traits::queue_handle_t queue{};
    std::uint8_t                            storage{};
    std::uint8_t                            output{};
    REQUIRE(osal_queue_create(&queue, &storage, 1U, 1U).ok());
    start = std::chrono::steady_clock::now();
    CHECK(osal_queue_receive(&queue, &output, 30) == microsal::error_code::timeout);
    CHECK(std::chrono::steady_clock::now() - start >= 30ms);
    CHECK(osal_queue_destroy(&queue).ok());
}

TEST_CASE("backend conformance: timespec conversion divides before multiplying")
{
    constexpr auto timeout = static_cast<microsal::tick_t>(std::numeric_limits<microsal::tick_t>::max() - 1U);
    timespec       before{};
    clock_gettime(CLOCK_MONOTONIC, &before);
    const auto deadline = microsal::detail::backend_timeout_adapter::to_abs_timespec(CLOCK_MONOTONIC, timeout);
    const auto seconds  = static_cast<std::uint64_t>(timeout) / 1000U;
    const auto room     = static_cast<std::uint64_t>(std::numeric_limits<time_t>::max() - before.tv_sec);
    if (seconds < room)
    {
        CHECK(static_cast<std::uint64_t>(deadline.tv_sec - before.tv_sec) >= seconds);
    }
    else
    {
        CHECK(deadline.tv_sec == std::numeric_limits<time_t>::max());
    }
    CHECK(deadline.tv_nsec >= 0);
    CHECK(deadline.tv_nsec < 1'000'000'000L);
}

TEST_CASE("backend conformance: priority readback is the canonical value of its native level")
{
    for (int steps = 1; steps <= microsal::PRIORITY_HIGHEST; ++steps)
    {
        int levels = 0;
        int last   = -1;
        for (microsal::priority_t priority = microsal::PRIORITY_LOWEST; priority <= microsal::PRIORITY_HIGHEST;
             ++priority)
        {
            const int                  step     = microsal::detail::osal_priority_to_step(priority, steps);
            const microsal::priority_t readback = microsal::detail::step_to_osal_priority(step, steps);
            CHECK(readback <= priority);
            CHECK(microsal::detail::osal_priority_to_step(readback, steps) == step);
            CHECK(microsal::detail::step_to_osal_priority(microsal::detail::osal_priority_to_step(readback, steps),
                                                          steps) == readback);
            if (step != last)
            {
                CHECK(step == last + 1);
                ++levels;
                last = step;
            }
        }
        CHECK(levels == steps + 1);
        CHECK(microsal::detail::osal_priority_to_step(microsal::PRIORITY_HIGHEST + 45, steps) == steps);
        CHECK(microsal::detail::osal_priority_to_step(microsal::PRIORITY_LOWEST - 5, steps) == 0);
        CHECK(microsal::detail::step_to_osal_priority(steps + 3, steps) == microsal::PRIORITY_HIGHEST);
        CHECK(microsal::detail::step_to_osal_priority(-3, steps) == microsal::PRIORITY_LOWEST);
    }
}

TEST_CASE("backend conformance: tick extender follows a 16-bit counter across wraps")
{
    microsal::detail::tick_extender<std::uint16_t> extender;
    std::uint64_t                                  truth = 0U;
    // Gaps up to one half period (32768 ticks) are allowed between reads.
    const std::array<std::uint64_t, 5> steps{1U, 32'768U, 12'345U, 32'767U, 7U};
    for (std::size_t i = 0; i < 100U; ++i)
    {
        truth += steps[i % steps.size()];
        CHECK(extender.now([&] { return static_cast<std::uint16_t>(truth); }) == truth);
    }
    CHECK(truth > 20U * 65'536U);
}

TEST_CASE("backend conformance: tick extender handles a first read in the upper half")
{
    microsal::detail::tick_extender<std::uint32_t> extender;
    CHECK(extender.now([] { return 0x9000'0000U; }) == 0x9000'0000ULL);
    CHECK(extender.now([] { return 0x0000'0010U; }) == 0x1'0000'0010ULL);
    CHECK(extender.now([] { return 0x8000'0000U; }) == 0x1'8000'0000ULL);
    CHECK(extender.now([] { return 0x8000'0001U; }) == 0x1'8000'0001ULL);
}

TEST_CASE("backend conformance: tick extender retries when another reader advances mid-read")
{
    microsal::detail::tick_extender<std::uint32_t> extender;
    bool                                           first = true;
    const std::uint64_t                            value = extender.now(
        [&]
        {
            if (first)
            {
                // Another reader runs between this reader's epoch load and its sample.
                first = false;
                CHECK(extender.now([] { return 0x8000'0000U; }) == 0x8000'0000ULL);
                CHECK(extender.now([] { return 0x0000'0008U; }) == 0x1'0000'0008ULL);
            }
            return 0x0000'0010U;
        });
    CHECK(value == 0x1'0000'0010ULL);
}

TEST_CASE("backend conformance: tick extender stays monotonic under concurrent readers")
{
    constexpr std::size_t                          reader_count     = 4U;
    constexpr std::size_t                          reads_per_reader = 100'000U;
    microsal::detail::tick_extender<std::uint16_t> extender;
    std::atomic<std::uint64_t>                     truth{0U};
    std::atomic<unsigned>                          failures{0U};
    const auto                                     read = [&] { return static_cast<std::uint16_t>(truth.load()); };
    std::vector<std::thread>                       readers;
    readers.reserve(reader_count);
    for (std::size_t t = 0U; t < reader_count; ++t)
    {
        readers.emplace_back(
            [&]
            {
                std::uint64_t previous = 0U;
                for (std::size_t i = 0U; i < reads_per_reader; ++i)
                {
                    const std::uint64_t floor = truth.fetch_add(1U) + 1U;
                    const std::uint64_t value = extender.now(read);
                    if (value < floor || value < previous || value > truth.load())
                    {
                        failures.fetch_add(1U);
                    }
                    previous = value;
                }
            });
    }
    for (auto& reader : readers)
    {
        reader.join();
    }
    CHECK(failures.load() == 0U);
    CHECK(extender.now(read) == reader_count * reads_per_reader);
}

TEST_CASE("backend conformance: tick extender passes a 64-bit counter through")
{
    microsal::detail::tick_extender<std::uint64_t> extender;
    CHECK(extender.now([] { return 0xFFFF'FFFF'FFFF'FFF0ULL; }) == 0xFFFF'FFFF'FFFF'FFF0ULL);
    CHECK(extender.now([] { return 5ULL; }) == 5ULL);
}

TEST_CASE("backend conformance: tick conversion to milliseconds")
{
    CHECK(microsal::detail::ticks_to_ms(98'304U + 16'384U, 32'768U) == 3'500);
    CHECK(microsal::detail::ticks_to_ms(1ULL << 40U, 0U) == static_cast<std::int64_t>(1ULL << 40U));
    CHECK(microsal::detail::ticks_to_ms(1ULL << 56U, 160'000'000U) == 450'359'962'737);
}

TEST_CASE("backend conformance: tick conversion saturates at the signed millisecond limit")
{
    using microsal::detail::ticks_to_ms;
    constexpr auto max_ms = std::numeric_limits<std::int64_t>::max();
    constexpr auto limit  = static_cast<std::uint64_t>(max_ms);
    for (const auto hz : {0U, 1'000U})
    {
        CHECK(ticks_to_ms(limit - 1U, hz) == max_ms - 1);
        CHECK(ticks_to_ms(limit, hz) == max_ms);
        CHECK(ticks_to_ms(limit + 1U, hz) == max_ms);
    }
    CHECK(ticks_to_ms(limit / 2U, 500U) == max_ms - 1);
    CHECK(ticks_to_ms(limit / 2U + 1U, 500U) == max_ms);
    CHECK(ticks_to_ms(std::numeric_limits<std::uint64_t>::max(), 1U) == max_ms);
}

TEST_CASE("backend conformance: tick conversion keeps fractional milliseconds exact at wide frequencies")
{
    using microsal::detail::ticks_to_ms;
    constexpr auto max = std::numeric_limits<std::uint64_t>::max();
    CHECK(ticks_to_ms(max / 2U, max) == 499);
    CHECK(ticks_to_ms(max / 2U + 1U, max) == 500);
    CHECK(ticks_to_ms(max - 1U, max) == 999);
    CHECK(ticks_to_ms(max, max / 2U + 1U) == 1'999);
}
#include "lifecycle_checks.hpp"
