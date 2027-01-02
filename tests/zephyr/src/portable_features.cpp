// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

#include <zephyr/ztest.h>
#include <zephyr/kernel.h>

#include "../../portable_feature_checks.hpp"

namespace
{
K_THREAD_STACK_DEFINE(wake_stack, 4096);

void check_feature(bool condition, const char* description)
{
    zexpect_true(condition, "%s", description);
}
}  // namespace

static_assert(microsal::active_capabilities::has_cpu_load_stats == IS_ENABLED(CONFIG_THREAD_RUNTIME_STATS));
static_assert(microsal::active_capabilities::has_high_resolution == IS_ENABLED(CONFIG_TIMER_HAS_64BIT_CYCLE_COUNTER));

ZTEST(osal_portable_features, test_queue_and_semaphore_contracts)
{
    osal_test::verify_queue_and_semaphore_contracts(check_feature);
    osal_test::verify_mutex_contention(check_feature, wake_stack, K_THREAD_STACK_SIZEOF(wake_stack));
}

ZTEST(osal_portable_features, test_notifications)
{
    osal_test::verify_notification_contract(check_feature);
}

ZTEST(osal_portable_features, test_memory_pool_recovery)
{
    osal_test::verify_pool_recovery(check_feature);
}

ZTEST(osal_portable_features, test_timer_lifecycle)
{
    osal_test::verify_timer_lifecycle(check_feature);
}

ZTEST(osal_portable_features, test_event_and_stream_contracts)
{
    osal_test::verify_event_and_stream_contracts(check_feature);
}

ZTEST(osal_portable_features, test_owned_zero_copy_loans)
{
    osal_test::verify_owned_loans(check_feature);
}

ZTEST(osal_portable_features, test_typed_topic_routing)
{
    osal_test::verify_typed_routing(check_feature);
}

ZTEST(osal_portable_features, test_checked_cancellation_lifecycle)
{
    osal_test::verify_checked_cancellation(check_feature);
}

ZTEST(osal_portable_features, test_event_driven_readiness)
{
    osal_test::verify_task_wakeup(check_feature, false, wake_stack, K_THREAD_STACK_SIZEOF(wake_stack));
}

ZTEST(osal_portable_features, test_event_driven_cancellation)
{
    osal_test::verify_task_wakeup(check_feature, true, wake_stack, K_THREAD_STACK_SIZEOF(wake_stack));
}

ZTEST(osal_portable_features, test_mutex_policy_and_diagnostics)
{
    osal_test::verify_policy_and_diagnostics(check_feature);
}

ZTEST(osal_portable_features, test_multi_object_waiting)
{
    osal_test::verify_object_waiting(check_feature);
}

ZTEST_SUITE(osal_portable_features, nullptr, nullptr, nullptr, nullptr, nullptr);
