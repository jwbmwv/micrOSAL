// SPDX-License-Identifier: Apache-2.0
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include <osal/concepts.hpp>
#include <osal/timer.hpp>

#include <array>
#include <cstddef>
#include <cstdint>

namespace
{
using cmsis_item             = std::array<std::byte, sizeof(std::uint32_t)>;
using threadx_item           = std::array<std::byte, 16U * sizeof(std::uint32_t)>;
using oversized_threadx_item = std::array<std::byte, 16U * sizeof(std::uint32_t) + 1U>;
}  // namespace

static_assert(osal::queue_element_for_backend<cmsis_item, osal::backend_cmsis_rtos>);
static_assert(!osal::queue_element_for_backend<std::uint64_t, osal::backend_cmsis_rtos>);
static_assert(osal::queue_element_for_backend<threadx_item, osal::backend_threadx>);
static_assert(!osal::queue_element_for_backend<oversized_threadx_item, osal::backend_threadx>);
static_assert(!osal::capabilities<osal::backend_threadx>::can_reclaim_after_start);
static_assert(!osal::capabilities<osal::backend_px5>::can_reclaim_after_start);
static_assert(!osal::delayable_work_backend<osal::backend_threadx>);
static_assert(!osal::delayable_work_backend<osal::backend_px5>);
static_assert(osal::delayable_work_backend<osal::backend_zephyr> ==
              osal::capabilities<osal::backend_zephyr>::can_reclaim_after_start);
static_assert(osal::timer::can_reclaim_after_start == osal::active_capabilities::can_reclaim_after_start);

TEST_CASE("backend extensions report queue limits and timer reclamation policy")
{
    CHECK(osal::capabilities<osal::backend_cmsis_rtos>::queue_max_item_bytes == sizeof(std::uint32_t));
    CHECK(osal::capabilities<osal::backend_threadx>::queue_max_item_bytes == 16U * sizeof(std::uint32_t));
    CHECK(osal::capabilities<osal::backend_px5>::queue_max_item_bytes == 16U * sizeof(std::uint32_t));
}
