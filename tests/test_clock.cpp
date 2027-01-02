// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file test_clock.cpp
/// @brief Tests for microsal::monotonic_clock, microsal::system_clock, and clock_utils.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include <microsal/microsal.hpp>
#include <limits>

namespace
{

struct fake_deadline_clock
{
    using rep        = std::int64_t;
    using period     = std::milli;
    using duration   = std::chrono::duration<rep, period>;
    using time_point = std::chrono::time_point<fake_deadline_clock>;

    static constexpr bool is_steady = true;

    static time_point now() noexcept { return current; }

    static time_point current;
};

fake_deadline_clock::time_point fake_deadline_clock::current{};

using fake_deadline = microsal::basic_deadline<fake_deadline_clock>;

}  // namespace

TEST_CASE("monotonic_clock::now returns positive time")
{
    const auto t  = microsal::monotonic_clock::now();
    const auto ms = t.time_since_epoch().count();
    CHECK(ms >= 0);
}

TEST_CASE("monotonic_clock is monotonically increasing")
{
    const auto t1 = microsal::monotonic_clock::now();
    microsal::thread::sleep_for(microsal::milliseconds{10});
    const auto t2 = microsal::monotonic_clock::now();
    CHECK(t2 >= t1);
}

TEST_CASE("monotonic_clock elapsed time is reasonable")
{
    const auto t1 = microsal::monotonic_clock::now();
    microsal::thread::sleep_for(microsal::milliseconds{50});
    const auto t2      = microsal::monotonic_clock::now();
    const auto elapsed = std::chrono::duration_cast<microsal::milliseconds>(t2 - t1);
    // Allow generous tolerance for CI scheduling jitter.
    CHECK(elapsed.count() >= 40);
    CHECK(elapsed.count() < 500);
}

TEST_CASE("clock_utils::ms_to_ticks round-trip")
{
    const microsal::tick_t ticks = microsal::clock_utils::ms_to_ticks(microsal::milliseconds{100});
    CHECK(ticks > 0);
    const auto ms = microsal::clock_utils::ticks_to_ms(ticks);
    // Should be approximately 100 ms (exact depends on tick period).
    CHECK(ms.count() >= 90);
    CHECK(ms.count() <= 110);
}

TEST_CASE("clock_utils::ms_to_ticks saturates before microsecond conversion overflows")
{
    constexpr auto overflow_threshold =
        microsal::milliseconds{static_cast<std::int64_t>((std::numeric_limits<std::uint64_t>::max() / 1'000U) + 1U)};

    const auto converted_threshold = microsal::clock_utils::ms_to_ticks(overflow_threshold);
    const auto converted_maximum   = microsal::clock_utils::ms_to_ticks(microsal::milliseconds::max());

    CHECK(converted_threshold > 1'000'000U);
    CHECK(converted_maximum > 1'000'000U);
    if constexpr (sizeof(microsal::tick_t) < sizeof(std::uint64_t))
    {
        CHECK(converted_threshold == (microsal::WAIT_FOREVER - 1U));
        CHECK(converted_maximum == (microsal::WAIT_FOREVER - 1U));
    }
}

TEST_CASE("clock conversions preserve fractional fixed rates and saturate narrow ticks")
{
    using wide   = microsal::detail::clock_tick_conversion<std::uint64_t, 32'768U>;
    using narrow = microsal::detail::clock_tick_conversion<std::uint16_t, 32'768U>;
    CHECK(wide::ms_to_ticks(microsal::milliseconds{-1}, 0U) == 0U);
    CHECK(wide::ms_to_ticks(microsal::milliseconds{0}, 0U) == 0U);
    CHECK(wide::ms_to_ticks(microsal::milliseconds{1}, 0U) == 33U);
    CHECK(wide::ms_to_ticks(microsal::milliseconds{30}, 0U) == 984U);
    CHECK(wide::ticks_to_ms(49'152U, 0U) == microsal::milliseconds{1500});
    CHECK(wide::ticks_to_ms(std::numeric_limits<std::uint64_t>::max(), 0U).count() == 562'949'953'421'311'999LL);
    CHECK(wide::ms_to_ticks(microsal::milliseconds::max(), 0U) == std::numeric_limits<std::uint64_t>::max() - 1U);
    CHECK(narrow::ms_to_ticks(microsal::milliseconds{1999}, 0U) == 65'504U);
    CHECK(narrow::ms_to_ticks(microsal::milliseconds{2000}, 0U) == 65'534U);
    CHECK(narrow::ms_to_ticks(microsal::milliseconds::max(), 0U) == 65'534U);
    CHECK(narrow::ticks_to_ms(65'535U, 0U) == microsal::milliseconds{1999});
}

TEST_CASE("clock conversions at slow fixed rates saturate reverse conversion")
{
    using slow              = microsal::detail::clock_tick_conversion<std::uint64_t, 1U>;
    using hundred_hz        = microsal::detail::clock_tick_conversion<std::uint64_t, 100U>;
    using millisecond       = microsal::detail::clock_tick_conversion<std::uint16_t, 1'000U>;
    constexpr auto boundary = static_cast<std::uint64_t>(microsal::milliseconds::max().count()) / 1'000U;
    CHECK(slow::ms_to_ticks(microsal::milliseconds{1}, 0U) == 1U);
    CHECK(slow::ms_to_ticks(microsal::milliseconds::max(), 0U) == boundary + 1U);
    CHECK(slow::ticks_to_ms(boundary, 0U).count() == 9'223'372'036'854'775'000LL);
    CHECK(slow::ticks_to_ms(boundary + 1U, 0U) == microsal::milliseconds::max());
    CHECK(hundred_hz::ms_to_ticks(microsal::milliseconds::max(), 0U) == 922'337'203'685'477'581ULL);
    CHECK(hundred_hz::ticks_to_ms(std::numeric_limits<std::uint64_t>::max(), 0U) == microsal::milliseconds::max());
    CHECK(millisecond::ms_to_ticks(microsal::milliseconds{65'533}, 0U) == 65'533U);
    CHECK(millisecond::ms_to_ticks(microsal::milliseconds{65'534}, 0U) == 65'534U);
    CHECK(millisecond::ms_to_ticks(microsal::milliseconds{65'535}, 0U) == 65'534U);
}

TEST_CASE("clock conversions with runtime periods avoid intermediate and result overflow")
{
    using wide   = microsal::detail::clock_tick_conversion<std::uint64_t, 0U>;
    using narrow = microsal::detail::clock_tick_conversion<std::uint16_t, 0U>;
    CHECK(wide::ms_to_ticks(microsal::milliseconds{1}, 1500U) == 1U);
    CHECK(wide::ms_to_ticks(microsal::milliseconds{3}, 1500U) == 2U);
    CHECK(wide::ms_to_ticks(microsal::milliseconds::max(), 1500U) == 6'148'914'691'236'517'205ULL);
    CHECK(wide::ms_to_ticks(microsal::milliseconds::max(), 1U) == std::numeric_limits<std::uint64_t>::max() - 1U);
    CHECK(narrow::ms_to_ticks(microsal::milliseconds{65}, 1U) == 65'000U);
    CHECK(narrow::ms_to_ticks(microsal::milliseconds{66}, 1U) == 65'534U);
    CHECK(wide::ticks_to_ms(1ULL << 63U, 2U).count() == 18'446'744'073'709'551LL);
    CHECK(wide::ticks_to_ms(std::numeric_limits<std::uint64_t>::max(), 1000U) == microsal::milliseconds::max());
    constexpr auto boundary = static_cast<std::uint64_t>(microsal::milliseconds::max().count()) / 2U;
    CHECK(wide::ticks_to_ms(boundary, 2000U) == microsal::milliseconds::max() - microsal::milliseconds{1});
    CHECK(wide::ticks_to_ms(boundary + 1U, 2000U) == microsal::milliseconds::max());
    CHECK(wide::ticks_to_ms(std::numeric_limits<std::uint64_t>::max(), std::numeric_limits<std::uint32_t>::max()) ==
          microsal::milliseconds::max());
    CHECK(narrow::ticks_to_ms(65'535U, 1500U) == microsal::milliseconds{98'302});
    CHECK(narrow::ms_to_ticks(microsal::milliseconds{2}, 0U) == 2U);
    CHECK(narrow::ticks_to_ms(2U, 0U) == microsal::milliseconds::zero());
}

TEST_CASE("clock tick period is non-zero")
{
    CHECK(osal_clock_tick_period_us() > 0);
}

TEST_CASE("system_clock::now returns a value")
{
    const auto t = microsal::system_clock::now();
    // System clock should return something (even if it falls back to monotonic).
    (void)t;
    CHECK(true);
}

TEST_CASE("high_resolution_clock reflects backend support")
{
    static_assert(microsal::high_resolution_clock::is_supported ==
                  microsal::supports_requirement<microsal::support_requirement::high_resolution_clock>);

    const auto before = microsal::high_resolution_clock::now();
    microsal::thread::sleep_for(microsal::milliseconds{5});
    const auto after = microsal::high_resolution_clock::now();
    CHECK(after >= before);

    const auto resolution = microsal::high_resolution_clock::resolution();
    CHECK(resolution.count() > 0);

    const auto tick_resolution =
        std::chrono::duration_cast<microsal::nanoseconds>(microsal::microseconds{osal_clock_tick_period_us()});
    if constexpr (microsal::high_resolution_clock::is_supported)
    {
        CHECK(resolution <= tick_resolution);
    }
    else
    {
        CHECK(resolution == tick_resolution);
    }
}

TEST_CASE("basic_deadline rounds relative timeouts up to the clock resolution")
{
    fake_deadline_clock::current = fake_deadline_clock::time_point{fake_deadline_clock::duration{10}};

    const auto timeout = fake_deadline::after(microsal::microseconds{1500});
    CHECK(timeout.expires_at() == fake_deadline_clock::time_point{fake_deadline_clock::duration{12}});
}

TEST_CASE("basic_deadline remaining saturates at zero")
{
    const auto expiry  = microsal::monotonic_clock::time_point{microsal::milliseconds{25}};
    const auto timeout = microsal::monotonic_deadline::at(expiry);

    CHECK_FALSE(timeout.expired(microsal::monotonic_clock::time_point{microsal::milliseconds{24}}));
    CHECK(timeout.remaining(microsal::monotonic_clock::time_point{microsal::milliseconds{24}}) ==
          microsal::milliseconds{1});
    CHECK(timeout.expired(expiry));
    CHECK(timeout.remaining(expiry) == microsal::milliseconds{0});
    CHECK(timeout.remaining(microsal::monotonic_clock::time_point{microsal::milliseconds{30}}) ==
          microsal::milliseconds{0});
}

TEST_CASE("basic_deadline saturates oversized relative timeouts")
{
    fake_deadline_clock::current = fake_deadline_clock::time_point::max() - fake_deadline_clock::duration{1};

    const auto timeout = fake_deadline::after(std::chrono::seconds{1});
    CHECK(timeout.expires_at() == fake_deadline_clock::time_point::max());
}
