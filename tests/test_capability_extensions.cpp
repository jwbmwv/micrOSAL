// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include <microsal/concepts.hpp>
#include <microsal/timer.hpp>

#include <array>
#include <cstddef>
#include <cstdint>

namespace
{
using cmsis_item             = std::array<std::byte, sizeof(std::uint32_t)>;
using threadx_item           = std::array<std::byte, 16U * sizeof(std::uint32_t)>;
using oversized_threadx_item = std::array<std::byte, 16U * sizeof(std::uint32_t) + 1U>;
}  // namespace

static_assert(microsal::queue_element_for_backend<cmsis_item, microsal::backend_cmsis_rtos>);
static_assert(!microsal::queue_element_for_backend<std::uint64_t, microsal::backend_cmsis_rtos>);
static_assert(microsal::queue_element_for_backend<threadx_item, microsal::backend_threadx>);
static_assert(!microsal::queue_element_for_backend<oversized_threadx_item, microsal::backend_threadx>);
static_assert(microsal::capabilities<microsal::backend_threadx>::can_reclaim_after_start);
static_assert(!microsal::capabilities<microsal::backend_px5>::can_reclaim_after_start);
static_assert(microsal::delayable_work_backend<microsal::backend_threadx>);
static_assert(!microsal::delayable_work_backend<microsal::backend_px5>);
static_assert(microsal::delayable_work_backend<microsal::backend_zephyr> ==
              microsal::capabilities<microsal::backend_zephyr>::can_reclaim_after_start);
static_assert(microsal::timer::can_reclaim_after_start == microsal::active_capabilities::can_reclaim_after_start);

TEST_CASE("backend extensions report queue limits and timer reclamation policy")
{
    CHECK(microsal::capabilities<microsal::backend_cmsis_rtos>::queue_max_item_bytes == sizeof(std::uint32_t));
    CHECK(microsal::capabilities<microsal::backend_threadx>::queue_max_item_bytes == 16U * sizeof(std::uint32_t));
    CHECK(microsal::capabilities<microsal::backend_px5>::queue_max_item_bytes == 16U * sizeof(std::uint32_t));
}
