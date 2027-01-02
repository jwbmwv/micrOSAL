// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

#include <doctest/doctest.h>
#include "../../portable_feature_checks.hpp"
#include "../../task_notify_contract.hpp"
#include <FreeRTOS.h>

static_assert(microsal::active_capabilities::has_thread_suspend_resume == (INCLUDE_vTaskSuspend == 1));
static_assert(microsal::active_capabilities::has_dynamic_thread_priority == (INCLUDE_vTaskPrioritySet == 1));

namespace
{
alignas(portBYTE_ALIGNMENT) StackType_t wake_stack[1024];
alignas(16) std::uint8_t notify_stack[65536];

void check_feature(bool condition, const char* description)
{
    CHECK_MESSAGE(condition, doctest::String{description});
}
}  // namespace

TEST_CASE("FreeRTOS portable features: queue and semaphore contracts")
{
    osal_test::verify_queue_and_semaphore_contracts(check_feature);
    osal_test::verify_mutex_contention(check_feature, wake_stack, sizeof(wake_stack));
}

TEST_CASE("FreeRTOS portable features: notifications")
{
    osal_test::verify_notification_contract(check_feature);
}

TEST_CASE("FreeRTOS portable features: task notification contract")
{
    osal_test::verify_task_notify_contract(check_feature, notify_stack, sizeof(notify_stack));
}

TEST_CASE("FreeRTOS portable features: memory pool recovery")
{
    osal_test::verify_pool_recovery(check_feature);
}

TEST_CASE("FreeRTOS portable features: timer lifecycle")
{
    osal_test::verify_timer_lifecycle(check_feature);
}

TEST_CASE("FreeRTOS portable features: event and stream contracts")
{
    osal_test::verify_event_and_stream_contracts(check_feature);
}

TEST_CASE("FreeRTOS portable features: owned zero-copy loans")
{
    osal_test::verify_owned_loans(check_feature);
}

TEST_CASE("FreeRTOS portable features: typed topic routing")
{
    osal_test::verify_typed_routing(check_feature);
}

TEST_CASE("FreeRTOS portable features: checked cancellation lifecycle")
{
    osal_test::verify_checked_cancellation(check_feature);
}

TEST_CASE("FreeRTOS portable features: event-driven readiness")
{
    osal_test::verify_task_wakeup(check_feature, false, wake_stack, sizeof(wake_stack));
}

TEST_CASE("FreeRTOS portable features: event-driven cancellation")
{
    osal_test::verify_task_wakeup(check_feature, true, wake_stack, sizeof(wake_stack));
}

TEST_CASE("FreeRTOS portable features: mutex policy and diagnostics")
{
    osal_test::verify_policy_and_diagnostics(check_feature);
}

TEST_CASE("FreeRTOS portable features: multi-object waiting")
{
    osal_test::verify_object_waiting(check_feature);
}
