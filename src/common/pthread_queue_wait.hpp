// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

#pragma once

#ifndef MICROSAL_SRC_COMMON_PTHREAD_QUEUE_WAIT_HPP
#define MICROSAL_SRC_COMMON_PTHREAD_QUEUE_WAIT_HPP

#include "backend_timeout_adapter.hpp"
#include <microsal/error.hpp>
#include <cerrno>
#include <pthread.h>

namespace microsal::detail
{
/// @brief Acquire a queue and wait for its predicate using one timeout budget.
/// @param[in,out] q          Queue whose mutex protects the count.
/// @param[in]     sending    Wait for space if true, data otherwise.
/// @param[in]     ticks      Poll, finite budget or infinite wait.
/// @param[in]     cond_abs   Deadline factory matching the condition variable clock.
/// @param[in]     timed_lock Backend mutex acquisition with its required clock.
/// @return Success leaves the mutex held. Failure leaves it unlocked.
template<class Queue, class Deadline, class Lock>
[[nodiscard]] result lock_ready_queue(Queue& q, bool sending, tick_t ticks, Deadline cond_abs, Lock timed_lock) noexcept
{
    timespec deadline{};
    int      rc;
    if (ticks == NO_WAIT)
    {
        rc = pthread_mutex_trylock(&q.mutex);
        if (rc == EBUSY)
            return error_code::would_block;
    }
    else if (ticks == WAIT_FOREVER)
        rc = pthread_mutex_lock(&q.mutex);
    else
    {
        // An immediately ready transfer needs no clock conversion. Once
        // blocking is necessary, use one condition deadline across all wakes.
        rc = pthread_mutex_trylock(&q.mutex);
        if (rc == 0 && (sending ? q.count < q.capacity : q.count != 0U))
            return ok();
        deadline = cond_abs(ticks);
        if (rc == EBUSY)
            rc = timed_lock(&q.mutex, deadline, ticks);
    }
    if (rc != 0)
        return rc == ETIMEDOUT ? error_code::timeout : error_code::unknown;

    auto* cond = sending ? &q.not_full : &q.not_empty;
    while (sending ? q.count >= q.capacity : q.count == 0U)
    {
        if (ticks == NO_WAIT)
        {
            pthread_mutex_unlock(&q.mutex);
            return error_code::would_block;
        }
        // Registered and removed with the predicate mutex held, including
        // timeout and spurious-wakeup paths. NuttX signals unconditionally.
        if constexpr (requires { q.sleepers; })
            ++q.sleepers;
        rc = ticks == WAIT_FOREVER ? pthread_cond_wait(cond, &q.mutex)
                                   : pthread_cond_timedwait(cond, &q.mutex, &deadline);
        if constexpr (requires { q.sleepers; })
            --q.sleepers;
        if (rc != 0)
        {
            pthread_mutex_unlock(&q.mutex);
            return rc == ETIMEDOUT ? error_code::timeout : error_code::unknown;
        }
    }
    return ok();
}
}  // namespace microsal::detail

#endif  // MICROSAL_SRC_COMMON_PTHREAD_QUEUE_WAIT_HPP
