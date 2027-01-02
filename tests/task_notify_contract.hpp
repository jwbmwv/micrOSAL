// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file task_notify_contract.hpp
/// @brief Backend-neutral checks for direct task notifications (overwrite, always pending).
/// @details Shared by RTOS harnesses whose backend sets has_task_notification. Waiters run in microsal::thread
///          workers because some backends only deliver notifications to threads created by micrOSAL.
#pragma once

#ifndef MICROSAL_TESTS_TASK_NOTIFY_CONTRACT_HPP
#define MICROSAL_TESTS_TASK_NOTIFY_CONTRACT_HPP

#include <microsal/semaphore.hpp>
#include <microsal/thread.hpp>

#include <cstddef>
#include <cstdint>

namespace osal_test
{

struct notify_probe
{
    enum class script : std::uint8_t
    {
        wait_once,        ///< wait_for_notification(wait_ms)
        poll_twice,       ///< two 0 ms polls
        entry_exit_masks  ///< C API: receive with exit mask, then poll with entry mask
    };

    microsal::semaphore  ready{microsal::semaphore_type::binary, 0U};
    microsal::semaphore  go{microsal::semaphore_type::binary, 0U};
    microsal::semaphore  done{microsal::semaphore_type::binary, 0U};
    script               what{script::wait_once};
    int                  wait_ms{2000};
    microsal::error_code rc[2]{microsal::error_code::not_initialized, microsal::error_code::not_initialized};
    std::uint32_t        value[2]{0xFFFFFFFFU, 0xFFFFFFFFU};

    static void worker(void* arg)
    {
        auto* p = static_cast<notify_probe*>(arg);
        p->ready.give();
        (void)p->go.take_for(microsal::milliseconds{5000});
        switch (p->what)
        {
        case script::wait_once:
            p->rc[0] = microsal::thread::wait_for_notification(microsal::milliseconds{p->wait_ms}, &p->value[0]).code();
            break;
        case script::poll_twice:
            p->rc[0] = microsal::thread::wait_for_notification(microsal::milliseconds{0}, &p->value[0]).code();
            p->rc[1] = microsal::thread::wait_for_notification(microsal::milliseconds{0}, &p->value[1]).code();
            break;
        case script::entry_exit_masks:
            p->rc[0] = osal_task_notify_wait(0xFFU, 0x03U, &p->value[0], microsal::NO_WAIT).code();
            p->rc[1] = osal_task_notify_wait(0x30U, 0x00U, &p->value[1], microsal::NO_WAIT).code();
            break;
        }
        p->done.give();
    }
};

/// @brief Runs one waiter script; @p before_go runs before the waiter starts, @p after_go while it waits.
template<typename Check, typename BeforeGo, typename AfterGo>
void run_notify_probe(Check& check, notify_probe& probe, std::uint8_t* stack, std::size_t stack_bytes,
                      BeforeGo before_go, AfterGo after_go)
{
    microsal::thread        t;
    microsal::thread_config cfg{};
    cfg.entry       = notify_probe::worker;
    cfg.arg         = &probe;
    cfg.priority    = microsal::PRIORITY_NORMAL;
    cfg.stack       = stack;
    cfg.stack_bytes = static_cast<microsal::stack_size_t>(stack_bytes);
    cfg.name        = "notify_probe";
    check(t.create(cfg).ok(), "notify waiter thread created");
    if (!t.valid())
    {
        return;
    }
    check(probe.ready.take_for(microsal::milliseconds{2000}), "notify waiter started");
    before_go(t);
    probe.go.give();
    after_go(t);
    check(probe.done.take_for(microsal::milliseconds{5000}), "notify waiter finished");
    check(t.join().ok(), "notify waiter joined");
}

/// @brief Verifies the task-notification contract documented in osal/thread.hpp.
/// @param check        Callable taking (bool condition, const char* description).
/// @param stack        Worker stack, reused sequentially by every case.
/// @param stack_bytes  Size of @p stack.
template<typename Check>
void verify_task_notify_contract(Check check, std::uint8_t* stack, std::size_t stack_bytes)
{
    using microsal::error_code;
    const auto nothing = [](microsal::thread&) {};

    {
        notify_probe p;
        run_notify_probe(check, p, stack, stack_bytes, nothing,
                         [&](microsal::thread& t)
                         {
                             microsal::this_thread::sleep_for(microsal::milliseconds{50});
                             check(t.notify().ok(), "notify() with the default value 0 succeeds");
                         });
        check(p.rc[0] == error_code::ok && p.value[0] == 0U, "value 0 wakes a blocked waiter");
    }
    {
        notify_probe p;
        run_notify_probe(
            check, p, stack, stack_bytes, [&](microsal::thread& t)
            { check(t.notify(0x1U).ok() && t.notify(0x2U).ok(), "two posts succeed"); }, nothing);
        check(p.rc[0] == error_code::ok && p.value[0] == 0x2U, "posts overwrite; the last value wins");
    }
    {
        notify_probe p;
        p.wait_ms = 20;
        run_notify_probe(check, p, stack, stack_bytes, nothing, nothing);
        check(p.rc[0] == error_code::timeout, "wait without a post times out");
        check(p.value[0] == 0U, "timeout still writes the current word to value_out");
    }
    {
        notify_probe p;
        p.what = notify_probe::script::poll_twice;
        run_notify_probe(
            check, p, stack, stack_bytes, [&](microsal::thread& t) { check(t.notify(0x5U).ok(), "post before poll"); },
            nothing);
        check(p.rc[0] == error_code::ok && p.value[0] == 0x5U, "a poll receives a pending post");
        check(p.rc[1] == error_code::timeout && p.value[1] == 0U, "receipt consumes the post and clears the word");
    }
    {
        notify_probe p;
        p.what = notify_probe::script::entry_exit_masks;
        run_notify_probe(
            check, p, stack, stack_bytes, [&](microsal::thread& t) { check(t.notify(0xFFU).ok(), "post 0xFF"); },
            nothing);
        check(p.rc[0] == error_code::ok && p.value[0] == 0xFFU,
              "clear_on_entry is ignored while a post is pending; value_out precedes clear_on_exit");
        check(p.rc[1] == error_code::timeout && p.value[1] == 0xCCU,
              "clear_on_exit applies after receipt and clear_on_entry applies when nothing is pending");
    }
}

}  // namespace osal_test

#endif  // MICROSAL_TESTS_TASK_NOTIFY_CONTRACT_HPP
