// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

#pragma once

#ifndef MICROSAL_TESTS_PORTABLE_FEATURE_CHECKS_HPP
#define MICROSAL_TESTS_PORTABLE_FEATURE_CHECKS_HPP

#include <microsal/bus/osal_signal_premium.hpp>
#include <microsal/delayable_work.hpp>
#include <microsal/diagnostics.hpp>
#include <microsal/event_flags.hpp>
#include <microsal/memory_pool.hpp>
#include <microsal/mutex.hpp>
#include <microsal/notification.hpp>
#include <microsal/object_wait_set.hpp>
#include <microsal/osal_c.h>
#include <microsal/queue.hpp>
#include <microsal/semaphore.hpp>
#include <microsal/stop_token.hpp>
#include <microsal/stream_buffer.hpp>
#include <microsal/thread.hpp>
#include <microsal/timer.hpp>
#include <microsal/wait_signal.hpp>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <utility>

namespace osal_test
{

template<typename Check>
void verify_mutex_contention(Check check, void* stack, microsal::stack_size_t bytes)
{
    struct probe
    {
        microsal::mutex  mutex;
        microsal::result poll{};
        microsal::result timed{};
    } state;
    const auto held = state.mutex.checked_lock();
    check(held.ok(), "owner locks mutex");
    if (!held.ok())
    {
        return;
    }
    microsal::thread_config cfg{};
    cfg.stack       = stack;
    cfg.stack_bytes = bytes;
    cfg.arg         = &state;
    cfg.entry       = [](void* arg)
    {
        auto& test = *static_cast<probe*>(arg);
        test.poll  = test.mutex.checked_lock(microsal::milliseconds{0});
        test.timed = test.mutex.checked_lock(microsal::milliseconds{10});
    };
    microsal::thread worker;
    const auto       created = worker.create(cfg);
    check(created.ok(), "create mutex contender");
    if (created.ok())
    {
        check(worker.join().ok(), "join mutex contender");
        check(state.poll == microsal::error_code::would_block, "mutex poll reports contention");
        check(state.timed == microsal::error_code::timeout, "finite mutex wait expires");
    }
    check(state.mutex.checked_unlock().ok(), "owner releases mutex");
}

template<typename Check>
void verify_queue_and_semaphore_contracts(Check check)
{
    using microsal::error_code;

    microsal::queue<std::uint8_t, 2> queue;
    check(queue.valid(), "queue initialization");
    if (!queue.valid())
    {
        return;
    }

    check(queue.empty() && queue.free_slots() == 2U, "queue starts empty with full capacity");
    check(queue.try_send(0x12U) && queue.try_send(0x34U), "queue accepts items up to capacity");
    check(queue.full() && !queue.try_send(0x56U), "full queue rejects an additional item");
    std::uint8_t value{};
    check(queue.try_receive(value) && value == 0x12U, "queue receives items in FIFO order");
    check(queue.try_receive(value) && value == 0x34U, "queue preserves the second FIFO item");
    check(queue.empty() && queue.free_slots() == 2U, "received items restore queue capacity");
    check(queue.close().ok(), "queue closes cleanly");

    microsal::semaphore semaphore{microsal::semaphore_type::counting, 0U, 2U};
    check(semaphore.valid(), "counting semaphore initialization");
    if (!semaphore.valid())
    {
        return;
    }

    check(semaphore.try_give() && semaphore.try_give(), "semaphore accepts tokens up to its limit");
    check(semaphore.checked_give() == error_code::overflow, "semaphore reports overflow above its limit");
    check(semaphore.try_take() && semaphore.try_take(), "semaphore returns each accepted token once");
    check(semaphore.checked_take(microsal::milliseconds{0}) == error_code::would_block,
          "empty semaphore poll reports would-block");
    check(semaphore.checked_take(microsal::milliseconds{10}) == error_code::timeout, "finite semaphore wait expires");
    check(semaphore.checked_give().ok() && semaphore.try_take(), "semaphore recovers after timeout");
    check(semaphore.close().ok(), "semaphore closes cleanly");
    check(semaphore.checked_give() == error_code::not_initialized, "closed semaphore rejects give");

    osal_queue_handle mailbox{};
    std::uint32_t     storage{};
    const auto        created = osal_c_queue_create(&mailbox, &storage, sizeof(storage), 1U);
    check(created == OSAL_OK, "C single-slot queue initialization");
    if (created != OSAL_OK)
    {
        return;
    }
    const auto    ticks = microsal::clock_utils::ms_to_ticks(microsal::milliseconds{10});
    std::uint32_t data  = 42U;
    check(osal_c_queue_send(&mailbox, &data, OSAL_NO_WAIT) == OSAL_OK, "C queue accepts first item");
    data = 73U;
    check(osal_c_queue_send(&mailbox, &data, OSAL_NO_WAIT) == OSAL_WOULD_BLOCK, "full C queue poll");
    check(osal_c_queue_send(&mailbox, &data, ticks) == OSAL_TIMEOUT, "full C queue finite wait");
    check(osal_c_queue_receive(&mailbox, &data, OSAL_NO_WAIT) == OSAL_OK && data == 42U, "C queue preserves copy");
    check(osal_c_queue_receive(&mailbox, &data, OSAL_NO_WAIT) == OSAL_WOULD_BLOCK, "empty C queue poll");
    check(osal_c_queue_receive(&mailbox, &data, ticks) == OSAL_TIMEOUT, "empty C queue finite wait");
    data = 91U;
    check(osal_c_queue_send(&mailbox, &data, OSAL_NO_WAIT) == OSAL_OK, "send recovers after expiry");
    data = 0U;
    check(osal_c_queue_receive(&mailbox, &data, ticks) == OSAL_OK && data == 91U, "receive recovers after expiry");
    check(osal_c_queue_destroy(&mailbox) == OSAL_OK, "C queue cleanup");
}

template<typename Check>
void verify_notification_contract(Check check)
{
    using microsal::notification_action;
    microsal::notification<2> note;
    check(note.valid(), "notification initialization");
    if (!note.valid())
    {
        return;
    }
    check(note.notify(3U, notification_action::overwrite, 1U).ok(), "post to second slot");
    check(note.notify(8U, notification_action::no_overwrite, 1U) == microsal::error_code::would_block,
          "pending slot rejects replacement");
    check(note.notify(4U, notification_action::set_bits, 1U).ok(), "merge pending bits");
    std::uint32_t value{};
    check(note.wait(0U, microsal::milliseconds{10}) == microsal::error_code::timeout, "other slot remains independent");
    check(note.wait(1U, microsal::milliseconds{0}, &value, 1U, 2U).ok() && value == 6U,
          "observe between entry and exit clears");
    check(!note.pending(1U) && note.peek(1U) == 4U, "consume pending state but preserve unmasked bits");
    check(note.notify(0U, notification_action::increment, 1U).ok() && note.peek(1U) == 5U, "increment retained value");
}

template<typename Check>
void verify_pool_recovery(Check check)
{
    alignas(std::max_align_t) std::uint8_t storage[64]{};
    microsal::memory_pool                  pool{storage, sizeof(storage), 32U, 2U};
    check(pool.valid(), "pool initialization");
    if (!pool.valid())
    {
        return;
    }
    void* first  = pool.allocate();
    void* second = pool.allocate();
    check(first != nullptr && second != nullptr && first != second, "two distinct pool blocks");
    check(pool.allocate() == nullptr, "exhausted pool rejects allocation");
    check(pool.deallocate(first).ok(), "release one block");
    void* reused = pool.allocate();
    check(reused == first && pool.available() == 0U, "only the released block can be reused");
    check(pool.deallocate(reused).ok(), "release reused block");
    check(pool.deallocate(second).ok() && pool.available() == 2U, "all blocks returned after exhaustion");
}

template<typename Check>
void verify_timer_lifecycle(Check check)
{
    // Keep the callback state alive even if a regression prevents close from fencing it.
    static std::atomic<unsigned> calls{0U};
    calls.store(0U, std::memory_order_relaxed);
    const auto      callback = [](void*) noexcept { calls.fetch_add(1U, std::memory_order_release); };
    microsal::timer timer{callback, nullptr, microsal::milliseconds{50}};
    check(microsal::timer::is_supported && timer.initialization_status().ok(), "advertised timer initializes");
    if (!timer.valid())
    {
        return;
    }
    check(timer.set_period(microsal::milliseconds{10}).ok() && !timer.is_active(),
          "period change preserves inactivity");
    if constexpr (microsal::timer::can_reclaim_after_start)
    {
        check(timer.start().ok(), "arm one-shot timer");
        const auto deadline = microsal::monotonic_deadline::after(microsal::milliseconds{1000});
        while (calls.load(std::memory_order_acquire) == 0U && !deadline.expired())
        {
            microsal::thread::sleep_for(microsal::milliseconds{1});
        }
        check(timer.close().ok(), "close after expiry");
        check(calls.load(std::memory_order_acquire) == 1U, "one-shot callback completed exactly once");
    }
    else
    {
        check(!microsal::delayable_work::is_supported, "transient delayed work requires timer reclamation");
    }
    check(timer.close().ok() && !timer.valid(), "timer cleanup is idempotent");
    check(timer.start() == microsal::error_code::not_initialized, "closed timer cannot restart");
}

template<typename Check>
void verify_event_and_stream_contracts(Check check)
{
    using microsal::error_code;
    constexpr microsal::milliseconds poll{0};
    constexpr microsal::milliseconds finite{10};
    microsal::event_flags            flags;
    check(flags.valid(), "event initialization");
    if (!flags.valid())
    {
        return;
    }
    microsal::event_bits_t actual{};
    check(flags.set(7U).ok(), "post multiple flags");
    check(flags.wait_any(9U, &actual, true, poll).ok() && actual == 1U && flags.get() == 6U, "consume only matches");
    check(flags.wait_all(3U, &actual, true, poll) == error_code::would_block && actual == 0U && flags.get() == 6U,
          "partial match does not clear flags");
    check(flags.set(1U).ok() && flags.wait_all(3U, &actual, true, poll).ok() && actual == 3U && flags.get() == 4U,
          "wait-all omits unrelated flags");
    check(flags.wait_any(1U, &actual, false, finite) == error_code::timeout && actual == 0U, "finite expiry");
    check(flags.wait_all(0U, nullptr, false, poll) == error_code::invalid_argument, "reject empty wait mask");

    microsal::stream_buffer<8, 4> stream;
    check(stream.valid(), "stream initialization");
    if (!stream.valid())
    {
        return;
    }
    char data[8]{};
    check(stream.try_send("ab", 2) && stream.try_receive(data, sizeof(data)) == 0, "respect receive threshold");
    check(stream.try_send("cdef", 4), "append to stream");
    check(!stream.try_send("WXYZ", 4) && stream.available() == 6, "poll rejection writes nothing");
    check(!stream.send_for("WXYZ", 4, finite) && stream.available() == 6, "timed rejection writes nothing");
    if constexpr (microsal::active_capabilities::has_isr_stream_buffer)
    {
        check(!stream.send_isr("WXYZ", 4).ok() && stream.available() == 6, "ISR rejection writes nothing");
    }
    check(stream.try_receive(data, 4) == 4 && std::memcmp(data, "abcd", 4) == 0, "preserve original bytes");
    if constexpr (microsal::active_capabilities::has_isr_stream_buffer)
    {
        check(stream.receive_isr(data, sizeof(data)) == 0, "ISR read respects threshold");
    }
    check(stream.try_send("WXYZ", 4) && stream.try_receive(data, sizeof(data)) == 6 &&
              std::memcmp(data, "efWXYZ", 6) == 0,
          "retry across ring wrap without duplicate prefix");
}

struct immovable_payload
{
    int value{};

    immovable_payload() noexcept                           = default;
    immovable_payload(const immovable_payload&)            = delete;
    immovable_payload& operator=(const immovable_payload&) = delete;
    immovable_payload(immovable_payload&&)                 = delete;
    immovable_payload& operator=(immovable_payload&&)      = delete;
};

template<typename Check>
void verify_owned_loans(Check check)
{
    using topic_type = microsal::zero_copy_signal<immovable_payload, 2, 1, 2>;
    topic_type::pool_type pool;
    topic_type            topic{pool};
    check(topic.valid(), "owned topic initialization");
    if (!topic.valid())
    {
        return;
    }

    microsal::subscriber_id first_id{}, second_id{};
    const bool              first_subscribed  = topic.subscribe(first_id);
    const bool              second_subscribed = topic.subscribe(second_id);
    check(first_subscribed && second_subscribed, "two subscriber registrations");
    if (!first_subscribed || !second_subscribed)
    {
        return;
    }

    auto producer = pool.try_loan();
    check(static_cast<bool>(producer), "producer loan acquisition");
    if (!producer)
    {
        return;
    }
    producer->value       = 42;
    const auto* address   = producer.get();
    const auto  published = topic.publish_zero_copy(std::move(producer));
    check(published.accepted == 2U && published.dropped == 0U, "exact zero-copy fanout");
    // NOLINTNEXTLINE(bugprone-use-after-move): accepted publication must leave the loan empty.
    check(!producer, "successful publication consumes producer ownership");

    topic_type::read_loan first, second;
    const bool            first_received  = topic.receive_loan(first_id, first);
    const bool            second_received = topic.receive_loan(second_id, second);
    check(first_received && second_received, "both subscribers receive loans");
    if (!first_received || !second_received)
    {
        return;
    }
    check(first.get() == address && second.get() == address, "subscribers share original payload address");
    check(first->value == 42 && second->value == 42, "shared payload remains intact");

    auto spare     = pool.try_loan();
    auto exhausted = pool.try_loan();
    check(static_cast<bool>(spare) && !exhausted, "pool capacity is enforced");
    const auto occupied = pool.diagnostics();
    if constexpr (microsal::diagnostics_enabled)
    {
        check(occupied.capacity == 2U && occupied.in_use == 2U && occupied.high_water == 2U,
              "pool diagnostics record actual occupancy and high-water mark");
        check(occupied.failures == 1U, "pool diagnostics record exhaustion");
    }
    else
    {
        check(occupied.capacity == 0U && occupied.in_use == 0U && occupied.high_water == 0U && occupied.failures == 0U,
              "disabled pool diagnostics return a zero snapshot");
    }
    spare.release();

    check(topic.unsubscribe(first_id), "first unsubscribe");
    check(topic.unsubscribe(second_id), "second unsubscribe");
    check(first->value == 42 && second->value == 42, "read loans survive unsubscribe");
    first.release();
    if constexpr (microsal::diagnostics_enabled)
    {
        check(pool.diagnostics().in_use == 1U, "last subscriber retains payload");
    }
    second.release();
    if constexpr (microsal::diagnostics_enabled)
    {
        check(pool.diagnostics().in_use == 0U, "last release returns pool slot");
    }
}

template<typename Check>
void verify_typed_routing(Check check)
{
    using topic_type = microsal::osal_signal_premium<int, 2, 2>;
    microsal::topic_registry<int, 2> registry;
    topic_type                       source, destination;
    const bool                       initialized = registry.valid() && source.valid() && destination.valid();
    check(initialized, "registry and copying topics initialize");
    if (!initialized)
    {
        return;
    }

    microsal::signal_id     target{};
    microsal::subscriber_id subscriber{};
    const bool              subscribed = destination.subscribe(subscriber);
    const bool              registered = registry.register_topic(destination, target);
    check(subscribed && registered, "topic registration and subscription");
    if (!subscribed || !registered)
    {
        if (registered)
        {
            check(registry.unregister_topic(target) == microsal::route_status::delivered, "registration cleanup");
        }
        return;
    }

    check(source.route_to(registry, target, 73) == microsal::route_status::delivered, "explicit typed routing");
    int received{};
    check(destination.try_receive(subscriber, received) && received == 73, "routed payload delivery");
    check(source.bind_registry(registry), "registry binding");
    check(source.route_to(target, 91), "bound routing");
    check(destination.try_receive(subscriber, received) && received == 91, "bound payload delivery");
    check(source.unbind_registry(), "registry unbinding");
    check(registry.unregister_topic(target) == microsal::route_status::delivered, "checked unregister");
    check(registry.dispatch(target, 0) == microsal::route_status::not_found, "stale route rejection");
    check(destination.unsubscribe(subscriber), "routing subscription cleanup");
}

inline void count_stop(void* argument) noexcept
{
    ++*static_cast<unsigned*>(argument);
}

template<typename Check>
void verify_checked_cancellation(Check check)
{
    microsal::stop_source source;
    check(source.initialization_status().ok(), "stop source initialization");
    if (!source.valid())
    {
        return;
    }
    unsigned                calls{};
    microsal::stop_callback callback{source.get_token(), count_stop, &calls};
    check(callback.status().ok(), "callback registration");
    bool first_request = false;
    check(source.request_stop(first_request).ok() && first_request, "first checked stop request");
    check(calls == 1U && source.get_token().stop_requested(), "callback dispatch and sticky token");
    first_request = true;
    check(source.request_stop(first_request).ok() && !first_request, "repeat request is successful but not first");
    check(calls == 1U, "callback executes exactly once");
    check(callback.close().ok(), "checked callback close");
    check(callback.close().ok(), "callback close is idempotent");

    microsal::stop_callback late{source.get_token(), count_stop, &calls};
    check(late.status().ok() && calls == 2U, "late registration dispatches synchronously");
    check(late.close().ok(), "late callback close");
    check(source.status().ok(), "source retains successful synchronization status");
}

struct wake_context
{
    microsal::wait_signal&            signal;
    microsal::semaphore&              entered;
    microsal::stop_token              token;
    std::atomic<bool>                 ready{false};
    std::atomic<microsal::error_code> announced{microsal::error_code::not_initialized};
    std::atomic<microsal::error_code> status{microsal::error_code::not_initialized};
};

inline void wait_worker(void* argument) noexcept
{
    auto&      context   = *static_cast<wake_context*>(argument);
    bool       announced = false;
    const auto predicate = [&]() noexcept
    {
        if (!announced)
        {
            context.announced.store(context.entered.checked_give().code(), std::memory_order_release);
            announced = true;
        }
        return context.ready.load(std::memory_order_acquire);
    };
    context.status.store(
        microsal::wait_until_ready(context.signal, predicate, microsal::milliseconds{1000}, context.token).code(),
        std::memory_order_release);
}

template<typename Check>
void verify_task_wakeup(Check check, bool cancel, void* stack, microsal::stack_size_t stack_bytes)
{
    check(microsal::wait_signal::is_supported, "blocking wake support advertised");
    microsal::wait_signal signal;
    microsal::stop_source source;
    microsal::semaphore   entered{microsal::semaphore_type::binary, 0U};
    const bool            initialized = signal.status().ok() && source.valid() && entered.valid();
    check(initialized, "native wake primitives initialize");
    if (!initialized)
    {
        return;
    }

    wake_context            context{signal, entered, cancel ? source.get_token() : microsal::stop_token{}};
    microsal::thread_config config{};
    config.entry = wait_worker;
    config.arg   = &context;
    if (stack != nullptr)
    {
        microsal::thread invalid;
        check(invalid.create(config) == microsal::error_code::invalid_argument,
              "missing native stack reports an error");
        check(invalid.initialization_status() == microsal::error_code::invalid_argument && !invalid.valid(),
              "failed creation retains initialization error without ownership");
    }
    config.stack       = stack;
    config.stack_bytes = stack_bytes;
    microsal::thread worker;
    const auto       created = worker.create(config);
    check(created.ok(), "native waiter thread creation");
    if (!created.ok())
    {
        return;
    }
    check(worker.create(config) == microsal::error_code::already_exists && worker.valid(),
          "duplicate creation preserves the first thread handle");
    check(entered.checked_take(microsal::milliseconds{1000}).ok(), "waiter reaches readiness probe");
    if (cancel)
    {
        bool first_request = false;
        check(source.request_stop(first_request).ok() && first_request, "cancellation signals registered waiter");
    }
    else
    {
        context.ready.store(true, std::memory_order_release);
        check(signal.notify().ok(), "producer explicitly notifies after state mutation");
    }
    check(worker.join().ok(), "waiter cooperatively joins");
    check(context.announced.load(std::memory_order_acquire) == microsal::error_code::ok, "waiter handshake succeeds");
    check(context.status.load(std::memory_order_acquire) ==
              (cancel ? microsal::error_code::cancelled : microsal::error_code::ok),
          "wait returns exact cancellation or readiness result");
    check(signal.status().ok() && source.status().ok(), "wake and cancellation retain successful status");
}

template<typename Check>
void verify_object_waiting(Check check)
{
    microsal::queue<int, 1> queue;
    microsal::queue<int, 1> other_queue;
    microsal::wait_signal   signal;
    microsal::stop_source   source;
    const bool initialized = queue.valid() && other_queue.valid() && signal.status().ok() && source.valid();
    check(initialized, "multi-object wait primitives initialize");
    if (!initialized)
    {
        return;
    }
    microsal::object_wait_set objects;
    check(objects.add(queue, 41).ok(), "queue readiness registration");
    check(objects.add(other_queue, 42).ok(), "second queue readiness registration");
    check(queue.send(37).ok() && other_queue.send(38).ok(), "both objects become ready");
    check(signal.notify().ok(), "producer notifies multi-object waiter");
    int         ids[2]{};
    std::size_t count{};
    check(objects.wait(signal, ids, 2U, count, microsal::milliseconds{100}).ok(), "event-driven multi-object wait");
    check(count == 2U && ids[0] == 41 && ids[1] == 42, "both readiness IDs are reported");
    int received{};
    check(queue.receive_for(received, microsal::milliseconds{0}) && received == 37, "readiness preserves queue data");
    check(other_queue.receive_for(received, microsal::milliseconds{0}) && received == 38,
          "readiness preserves second queue data");
    bool first_request = false;
    check(source.request_stop(first_request).ok() && first_request, "multi-object wait cancellation request");
    check(objects.wait(signal, ids, 2U, count, microsal::milliseconds{100}, source.get_token()) ==
                  microsal::error_code::cancelled &&
              count == 0U,
          "cancelled multi-object wait reports no ready objects");
}

template<typename Check>
void verify_policy_and_diagnostics(Check check)
{
    check(microsal::mutex::supports_protocol(microsal::mutex_protocol::priority_inheritance),
          "inheritance support advertised");
    microsal::mutex_config config{};
    config.protocol = microsal::mutex_protocol::priority_inheritance;
    microsal::mutex mutex{config};
    check(mutex.initialization_status().ok(), "explicit priority-inheritance policy initializes");
    if (!mutex.valid())
    {
        return;
    }
    {
        microsal::mutex::checked_lock_guard guard{mutex};
        check(guard.status().ok() && guard.owns_lock(), "checked guard owns acquired mutex");
        check(guard.unlock().ok() && !guard.owns_lock(), "checked guard releases ownership");
    }
    check(mutex.close().ok() && mutex.close().ok(), "mutex close is checked and idempotent");

    const auto              before = microsal::diagnostics(microsal::diagnostic_resource::queue).snapshot();
    microsal::queue<int, 1> queue;
    check(queue.initialization_status().ok(), "queue initialization preserves result");
    if (!queue.valid())
    {
        return;
    }
    if constexpr (microsal::diagnostics_enabled)
    {
        check(microsal::diagnostics(microsal::diagnostic_resource::queue).snapshot().in_use == before.in_use + 1U,
              "global diagnostics count owning queue handle");
    }
    check(queue.send(42).ok(), "first checked queue send succeeds");
    check(!queue.try_send(43), "full queue rejects nonblocking send");
    check(queue.count() == 1U, "queue count samples backlog for diagnostics");
    const auto statistics = queue.statistics();
    if constexpr (microsal::diagnostics_enabled)
    {
        check(statistics.capacity == 1U && statistics.high_water == 1U && statistics.failures == 1U,
              "instance diagnostics measure capacity, high-water and failed send");
    }
    int value{};
    check(queue.receive_for(value, microsal::milliseconds{0}) && value == 42,
          "queue data remains intact after failed send");
    check(queue.close().ok() && queue.close().ok(), "queue close is checked and idempotent");
    if constexpr (microsal::diagnostics_enabled)
    {
        check(microsal::diagnostics(microsal::diagnostic_resource::queue).snapshot().in_use == before.in_use,
              "global diagnostics return to baseline after close");
    }
}

}  // namespace osal_test

#endif  // MICROSAL_TESTS_PORTABLE_FEATURE_CHECKS_HPP
