// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file test_queue.cpp
/// @brief Tests for microsal::queue<T, N>.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include <microsal/microsal.hpp>
#include <atomic>
#include <utility>

#if defined(OSAL_TEST_QUEUE_FAULT_INJECTION)
namespace
{
thread_local microsal::error_code queue_create_failure{microsal::error_code::ok};
thread_local microsal::error_code queue_receive_failure{microsal::error_code::ok};
}  // namespace

extern "C" microsal::result osal_test_real_queue_create(microsal::active_traits::queue_handle_t* handle, void* buffer,
                                                        std::size_t item_size, std::size_t capacity) noexcept
    asm("__real_osal_queue_create");
extern "C" microsal::result osal_test_real_queue_receive(microsal::active_traits::queue_handle_t* handle, void* item,
                                                         microsal::tick_t timeout) noexcept
    asm("__real_osal_queue_receive");

extern "C" microsal::result osal_test_wrap_queue_create(microsal::active_traits::queue_handle_t* handle, void* buffer,
                                                        std::size_t item_size, std::size_t capacity) noexcept
    asm("__wrap_osal_queue_create");
extern "C" microsal::result osal_test_wrap_queue_receive(microsal::active_traits::queue_handle_t* handle, void* item,
                                                         microsal::tick_t timeout) noexcept
    asm("__wrap_osal_queue_receive");

extern "C" microsal::result osal_test_wrap_queue_create(microsal::active_traits::queue_handle_t* handle, void* buffer,
                                                        std::size_t item_size, std::size_t capacity) noexcept
{
    if (queue_create_failure != microsal::error_code::ok)
    {
        return std::exchange(queue_create_failure, microsal::error_code::ok);
    }
    return osal_test_real_queue_create(handle, buffer, item_size, capacity);
}

extern "C" microsal::result osal_test_wrap_queue_receive(microsal::active_traits::queue_handle_t* handle, void* item,
                                                         microsal::tick_t timeout) noexcept
{
    if (queue_receive_failure != microsal::error_code::ok)
    {
        return std::exchange(queue_receive_failure, microsal::error_code::ok);
    }
    return osal_test_real_queue_receive(handle, item, timeout);
}
#endif

#if defined(__cpp_lib_expected) && __cpp_lib_expected >= 202202L
namespace
{

template<typename Queue>
concept expected_receivable_queue = requires(Queue& queue) {
    queue.receive_expected();
    queue.try_receive_expected();
};

}  // namespace
#endif

TEST_CASE("queue: construction succeeds")
{
    microsal::queue<std::uint32_t, 4> q;
    CHECK(q.valid());
}

TEST_CASE("queue: starts empty")
{
    microsal::queue<std::uint32_t, 4> q;
    REQUIRE(q.valid());
    CHECK(q.empty());
    CHECK_FALSE(q.full());
    CHECK(q.count() == 0);
    CHECK(q.free_slots() == 4);
}

TEST_CASE("queue: send and receive single item")
{
    microsal::queue<std::uint32_t, 4> q;
    REQUIRE(q.valid());

    REQUIRE(q.send(42U).ok());
    CHECK(q.count() == 1);

    std::uint32_t val = 0;
    REQUIRE(q.receive(val).ok());
    CHECK(val == 42U);
    CHECK(q.empty());
}

TEST_CASE("queue: FIFO ordering")
{
    microsal::queue<std::uint32_t, 4> q;
    REQUIRE(q.valid());

    REQUIRE(q.send(1U).ok());
    REQUIRE(q.send(2U).ok());
    REQUIRE(q.send(3U).ok());

    std::uint32_t val = 0;
    REQUIRE(q.receive(val).ok());
    CHECK(val == 1U);
    REQUIRE(q.receive(val).ok());
    CHECK(val == 2U);
    REQUIRE(q.receive(val).ok());
    CHECK(val == 3U);
}

TEST_CASE("queue: full detection")
{
    microsal::queue<std::uint32_t, 2> q;
    REQUIRE(q.valid());

    REQUIRE(q.try_send(10U));
    REQUIRE(q.try_send(20U));
    CHECK(q.full());
    CHECK_FALSE(q.try_send(30U));
}

TEST_CASE("queue: try_receive on empty returns false")
{
    microsal::queue<std::uint32_t, 4> q;
    REQUIRE(q.valid());

    std::uint32_t val = 0;
    CHECK_FALSE(q.try_receive(val));
}

TEST_CASE("queue: peek does not remove item")
{
    microsal::queue<std::uint32_t, 4> q;
    REQUIRE(q.valid());

    REQUIRE(q.send(99U).ok());

    std::uint32_t val = 0;
    CHECK(q.peek(val));
    CHECK(val == 99U);
    CHECK(q.count() == 1);  // Still there.
}

TEST_CASE("queue: struct type")
{
    struct msg_t
    {
        std::uint16_t id;
        std::uint32_t payload;
    };

    microsal::queue<msg_t, 8> q;
    REQUIRE(q.valid());

    msg_t out{42, 0xDEADBEEF};
    REQUIRE(q.send(out).ok());

    msg_t in{};
    REQUIRE(q.receive(in).ok());
    CHECK(in.id == 42);
    CHECK(in.payload == 0xDEADBEEF);
}

TEST_CASE("queue: cross-thread send/receive")
{
    static microsal::queue<std::uint32_t, 4> q;
    REQUIRE(q.valid());

    auto producer = [](void*)
    {
        for (std::uint32_t i = 1; i <= 3; ++i)
        {
            (void)q.send(i);
        }
    };

    alignas(16) static std::uint8_t stack[65536];
    microsal::thread                t;
    microsal::thread_config         cfg{};
    cfg.entry       = producer;
    cfg.arg         = nullptr;
    cfg.stack       = stack;
    cfg.stack_bytes = sizeof(stack);
    cfg.name        = "q_prod";
    REQUIRE(t.create(cfg).ok());

    std::uint32_t val = 0;
    for (std::uint32_t i = 1; i <= 3; ++i)
    {
        REQUIRE(q.receive(val).ok());
        CHECK(val == i);
    }

    REQUIRE(t.join().ok());
}

#if defined(__cpp_lib_expected) && __cpp_lib_expected >= 202202L
TEST_CASE("queue: receive_expected and try_receive_expected")
{
    microsal::queue<std::uint32_t, 4> q;
    REQUIRE(q.valid());

    auto exp_empty = q.try_receive_expected();
    REQUIRE_FALSE(exp_empty.has_value());
    CHECK(exp_empty.error() == microsal::error_code::would_block);

    REQUIRE(q.send(100U).ok());
    REQUIRE(q.send(200U).ok());

    auto exp_try = q.try_receive_expected();
    REQUIRE(exp_try.has_value());
    CHECK(*exp_try == 100U);

    auto exp_recv = q.receive_expected();
    REQUIRE(exp_recv.has_value());
    CHECK(*exp_recv == 200U);
    CHECK(q.empty());
}

TEST_CASE("queue: expected receive requires nonthrowing value construction")
{
    struct no_default_message
    {
        no_default_message() = delete;
        std::uint32_t value;
    };
    struct throwing_default_message
    {
        throwing_default_message() noexcept(false);
        std::uint32_t value;
    };

    static_assert(microsal::queue_element<no_default_message>);
    static_assert(microsal::queue_element<throwing_default_message>);
    static_assert(expected_receivable_queue<microsal::queue<std::uint32_t, 2>>);
    static_assert(!expected_receivable_queue<microsal::queue<no_default_message, 2>>);
    static_assert(!expected_receivable_queue<microsal::queue<throwing_default_message, 2>>);
    static_assert(requires(microsal::queue<no_default_message, 2>& queue, no_default_message& item) {
        queue.receive(item);
        queue.try_receive(item);
    });

    microsal::queue<std::uint32_t, 2> queue;
    REQUIRE(queue.valid());
    CHECK(noexcept(queue.receive_expected()));
    CHECK(noexcept(queue.try_receive_expected()));
}

#if defined(OSAL_TEST_QUEUE_FAULT_INJECTION)
TEST_CASE("queue: expected receive reports failed initialization")
{
    queue_create_failure = microsal::error_code::out_of_resources;
    microsal::queue<std::uint32_t, 2> queue;
    REQUIRE_FALSE(queue.valid());

    const auto nonblocking = queue.try_receive_expected();
    REQUIRE_FALSE(nonblocking.has_value());
    CHECK(nonblocking.error() == microsal::error_code::not_initialized);
    const auto blocking = queue.receive_expected();
    REQUIRE_FALSE(blocking.has_value());
    CHECK(blocking.error() == microsal::error_code::not_initialized);
}

TEST_CASE("queue: expected receive preserves backend failures")
{
    microsal::queue<std::uint32_t, 2> queue;
    REQUIRE(queue.valid());
    REQUIRE(queue.try_send(42U));

    for (const auto error :
         {microsal::error_code::not_initialized, microsal::error_code::isr_invalid, microsal::error_code::unknown})
    {
        queue_receive_failure  = error;
        const auto nonblocking = queue.try_receive_expected();
        REQUIRE_FALSE(nonblocking.has_value());
        CHECK(nonblocking.error() == error);

        queue_receive_failure = error;
        const auto blocking   = queue.receive_expected();
        REQUIRE_FALSE(blocking.has_value());
        CHECK(blocking.error() == error);
        CHECK(queue.count() == 1U);
    }

    const auto recovered = queue.try_receive_expected();
    REQUIRE(recovered.has_value());
    CHECK(*recovered == 42U);
}
#endif
#endif

TEST_CASE("queue: snapshots are safe during concurrent mutation")
{
    microsal::queue<std::uint32_t, 4> q;
    REQUIRE(q.valid());

    struct producer_state
    {
        microsal::queue<std::uint32_t, 4>* queue;
        std::atomic<bool>                  complete{false};
    } state{&q};

    auto producer = [](void* arg)
    {
        auto* const producer = static_cast<producer_state*>(arg);
        for (std::uint32_t value = 0U; value < 1'000U; ++value)
        {
            while (!producer->queue->try_send(value))
            {
                microsal::thread::yield();
            }
        }
        producer->complete.store(true);
    };

    alignas(16) std::uint8_t stack[65536];
    microsal::thread         t;
    microsal::thread_config  cfg{};
    cfg.entry       = producer;
    cfg.arg         = &state;
    cfg.stack       = stack;
    cfg.stack_bytes = sizeof(stack);
    cfg.name        = "q_snapshot";
    REQUIRE(t.create(cfg).ok());

    std::uint32_t value = 0U;
    while (!state.complete.load() || !q.empty())
    {
        CHECK(q.count() <= q.capacity);
        CHECK(q.free_slots() <= q.capacity);
        (void)q.try_receive(value);
        microsal::thread::yield();
    }

    REQUIRE(t.join().ok());
}

#if defined(OSAL_TEST_PTHREAD_TIMING)
#include <cerrno>
#include <pthread.h>
#include <thread>
#include "../src/common/pthread_queue_wait.hpp"

TEST_CASE("ready finite queue transfers need no deadline or timed lock")
{
    struct
    {
        pthread_mutex_t mutex     = PTHREAD_MUTEX_INITIALIZER;
        pthread_cond_t  not_empty = PTHREAD_COND_INITIALIZER;
        pthread_cond_t  not_full  = PTHREAD_COND_INITIALIZER;
        unsigned        count = 0, capacity = 1;
    } q;
    unsigned calls{};
    auto     deadline = [&](microsal::tick_t)
    {
        ++calls;
        return timespec{};
    };
    auto lock = [&](pthread_mutex_t*, const timespec&, microsal::tick_t)
    {
        ++calls;
        return ETIMEDOUT;
    };
    for (bool sending : {true, false})
    {
        q.count = sending ? 0U : 1U;
        REQUIRE(microsal::detail::lock_ready_queue(q, sending, 50U, deadline, lock).ok());
        REQUIRE(pthread_mutex_unlock(&q.mutex) == 0);
    }
    CHECK(calls == 0U);
    CHECK(pthread_cond_destroy(&q.not_empty) == 0);
    CHECK(pthread_cond_destroy(&q.not_full) == 0);
    CHECK(pthread_mutex_destroy(&q.mutex) == 0);
}

namespace
{
thread_local int              wakeups = -1;
thread_local timespec         first_deadline{};
thread_local bool             deadline_changed = false;
thread_local pthread_mutex_t* queue_mutex      = nullptr;
thread_local int              sleep_calls      = -1;
thread_local long             resumed_ns       = 0;
}  // namespace

extern "C" int fault_real_pthread_cond_timedwait(pthread_cond_t*, pthread_mutex_t*,
                                                 const timespec*) asm("__real_pthread_cond_timedwait");
extern "C" int fault_wrap_pthread_cond_timedwait(pthread_cond_t* cond, pthread_mutex_t* mutex,
                                                 const timespec* deadline) asm("__wrap_pthread_cond_timedwait");
extern "C" int fault_wrap_pthread_cond_timedwait(pthread_cond_t* cond, pthread_mutex_t* mutex, const timespec* deadline)
{
    if (wakeups < 0)
        return fault_real_pthread_cond_timedwait(cond, mutex, deadline);
    queue_mutex = mutex;
    if (wakeups == 0)
        first_deadline = *deadline;
    else if (first_deadline.tv_sec != deadline->tv_sec || first_deadline.tv_nsec != deadline->tv_nsec)
        deadline_changed = true;
    if (++wakeups > 3)
        return ETIMEDOUT;
    pthread_mutex_unlock(mutex);
    std::this_thread::sleep_for(std::chrono::milliseconds{1});
    return pthread_mutex_lock(mutex);
}

extern "C" int fault_real_nanosleep(const timespec*, timespec*) asm("__real_nanosleep");
extern "C" int fault_wrap_nanosleep(const timespec* request, timespec* remaining) asm("__wrap_nanosleep");
extern "C" int fault_wrap_nanosleep(const timespec* request, timespec* remaining)
{
    if (sleep_calls < 0)
        return fault_real_nanosleep(request, remaining);
    if (++sleep_calls == 1)
    {
        if (remaining)
            *remaining = timespec{0, 7000000};
        errno = EINTR;
        return -1;
    }
    resumed_ns = request->tv_nsec;
    return 0;
}

TEST_CASE("thread: interrupted sleep resumes only the remaining duration")
{
    sleep_calls = 0;
    microsal::thread::sleep_for(microsal::milliseconds{20});
    CHECK(sleep_calls == 2);
    CHECK(resumed_ns == 7000000);
    sleep_calls = -1;
}

TEST_CASE("queue: spurious wakes preserve deadlines and contention respects polling and finite waits")
{
    microsal::active_traits::queue_handle_t queue{};
    int                                     storage{};
    REQUIRE(osal_queue_create(&queue, &storage, sizeof(storage), 1U).ok());
    int  value   = 1;
    bool sending = false;
    SUBCASE("full queue")
    {
        sending = true;
    }
    SUBCASE("empty queue")
    {
        sending = false;
    }
    const auto transfer = [&](bool send, microsal::tick_t ticks)
    { return send ? osal_queue_send(&queue, &value, ticks) : osal_queue_receive(&queue, &value, ticks); };
    if (sending)
        REQUIRE(transfer(true, microsal::NO_WAIT).ok());
    deadline_changed  = false;
    queue_mutex       = nullptr;
    wakeups           = 0;
    const auto status = transfer(sending, 100U);
    CHECK(wakeups == 4);
    CHECK_FALSE(deadline_changed);
    wakeups = -1;
    CHECK(status == microsal::error_code::timeout);
    REQUIRE(queue_mutex != nullptr);

    // Make the predicate true so only internal lock contention can prevent success.
    REQUIRE(transfer(!sending, microsal::NO_WAIT).ok());
    REQUIRE(pthread_mutex_lock(queue_mutex) == 0);
    microsal::result                    poll{};
    microsal::result                    timed{};
    std::chrono::steady_clock::duration elapsed{};
    std::thread                         contender(
        [&]
        {
            poll             = transfer(sending, microsal::NO_WAIT);
            const auto start = std::chrono::steady_clock::now();
            timed            = transfer(sending, 5U);
            elapsed          = std::chrono::steady_clock::now() - start;
        });
    contender.join();
    pthread_mutex_unlock(queue_mutex);
    CHECK(poll == microsal::error_code::would_block);
    CHECK(timed == microsal::error_code::timeout);
    CHECK(elapsed >= std::chrono::milliseconds{5});
    CHECK(transfer(sending, microsal::NO_WAIT).ok());
    CHECK(osal_queue_destroy(&queue).ok());
}
#endif
