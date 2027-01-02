// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include <microsal/microsal.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>
#include <sys/wait.h>
#include <unistd.h>

static thread_local bool use_fake_clock{};
static microsal::tick_t  fake_ticks{};
static unsigned          clock_reads{};
static microsal::tick_t  read_test_tick() noexcept
{
    if (!use_fake_clock)
        return osal_clock_ticks();
    ++clock_reads;
    return fake_ticks;
}
#define osal_clock_ticks read_test_tick
#include "../src/common/emulated_support.inl"
#undef osal_clock_ticks

TEST_CASE("shared deadline skips sentinel clock reads and handles tick wrap")
{
    use_fake_clock = true;
    clock_reads    = 0;
    CHECK(emu_deadline{microsal::NO_WAIT}.remaining() == microsal::NO_WAIT);
    CHECK(emu_deadline{microsal::WAIT_FOREVER}.remaining() == microsal::WAIT_FOREVER);
    CHECK(clock_reads == 0);
    fake_ticks = microsal::WAIT_FOREVER - 2U;
    const emu_deadline deadline{5U};
    fake_ticks = 0U;
    CHECK(deadline.remaining() == 2U);
    fake_ticks = 2U;
    CHECK(deadline.remaining() == microsal::NO_WAIT);
    use_fake_clock = false;
}

// Measure exhausted-pool sleeps with a deterministic clock and a long probe interval.
static unsigned         pool_sleeps{};
static microsal::result simulate_sleep(microsal::active_traits::semaphore_handle_t*, microsal::tick_t ticks) noexcept
{
    ++pool_sleeps;
    fake_ticks += ticks;
    return microsal::error_code::timeout;
}
#ifndef OSAL_EMULATED_MPOOL_MAX_PROBE_TICKS
#define OSAL_EMULATED_MPOOL_MAX_PROBE_TICKS 128U
#endif
#define osal_semaphore_take simulate_sleep
#define osal_memory_pool_create test_pool_create
#define osal_memory_pool_destroy test_pool_destroy
#define osal_memory_pool_allocate test_pool_allocate
#define osal_memory_pool_allocate_timed test_pool_allocate_timed
#define osal_memory_pool_deallocate test_pool_deallocate
#define osal_memory_pool_available test_pool_available
#include "../src/common/emulated_memory_pool.inl"
#undef osal_semaphore_take
#undef osal_memory_pool_create
#undef osal_memory_pool_destroy
#undef osal_memory_pool_allocate
#undef osal_memory_pool_allocate_timed
#undef osal_memory_pool_deallocate
#undef osal_memory_pool_available

TEST_CASE("pool probe interval bounds idle wakeups and clips the final sleep")
{
    microsal::active_traits::memory_pool_handle_t pool{};
    std::uintptr_t                                block{};
    REQUIRE(test_pool_create(&pool, &block, sizeof block, sizeof block, 1, nullptr).ok());
    REQUIRE(test_pool_allocate(&pool) == &block);
    use_fake_clock = true;
    fake_ticks     = 0;
    pool_sleeps    = 0;
    CHECK(test_pool_allocate_timed(&pool, 500U) == nullptr);
    use_fake_clock = false;
    CHECK(fake_ticks == 500U);
    CHECK(pool_sleeps == 1U + 499U / OSAL_EMULATED_MPOOL_MAX_PROBE_TICKS);
    CHECK(test_pool_deallocate(&pool, &block).ok());
    CHECK(test_pool_destroy(&pool).ok());
}

// Exercise the static emulations even when the hosted backend uses native objects.
static bool             fail_notification{};
static microsal::result post_waiter(microsal::active_traits::semaphore_handle_t* sem) noexcept
{
    return fail_notification ? microsal::result{microsal::error_code::unknown} : osal_semaphore_give(sem);
}
#define osal_semaphore_give post_waiter
#define osal_condvar_create test_condvar_create
#define osal_condvar_destroy test_condvar_destroy
#define osal_condvar_wait test_condvar_wait
#define osal_condvar_notify_one test_condvar_notify_one
#define osal_condvar_notify_all test_condvar_notify_all
#include "../src/common/emulated_condvar.inl"
#undef osal_semaphore_give
#undef osal_condvar_create
#undef osal_condvar_destroy
#undef osal_condvar_wait
#undef osal_condvar_notify_one
#undef osal_condvar_notify_all

#define osal_work_queue_create test_work_queue_create
#define osal_work_queue_destroy test_work_queue_destroy
#define osal_work_queue_submit test_work_queue_submit
#define osal_work_queue_submit_from_isr test_work_queue_submit_from_isr
#define osal_work_queue_flush test_work_queue_flush
#define osal_work_queue_cancel_all test_work_queue_cancel_all
#define osal_work_queue_pending test_work_queue_pending
static bool worker_is_current(microsal::active_traits::thread_handle_t* h) noexcept
{
    return pthread_equal(pthread_self(), *static_cast<pthread_t*>(h->native)) != 0;
}
static std::atomic<unsigned> wake_posts{};
static microsal::result      count_worker_wakes(microsal::active_traits::semaphore_handle_t* sem) noexcept
{
    ++wake_posts;
    return osal_semaphore_give(sem);
}
// Hold the worker before dequeue so cancellation can retire a complete snapshot.
static std::atomic<bool>     pause_worker{};
static std::atomic<unsigned> registered_flushers{};
static thread_local bool     track_flush{};
static thread_local unsigned failed_broadcasts{}, broadcast_calls{};
static microsal::result wait_for_work(microsal::active_traits::semaphore_handle_t* sem, microsal::tick_t ticks) noexcept
{
    while (pause_worker.load())
        std::this_thread::yield();
    return osal_semaphore_take(sem, ticks);
}
static microsal::result wait_for_flush(microsal::active_traits::condvar_handle_t* cv,
                                       microsal::active_traits::mutex_handle_t* mutex, microsal::tick_t ticks) noexcept
{
    if (track_flush)
    {
        track_flush = false;
        ++registered_flushers;
    }
    return osal_condvar_wait(cv, mutex, ticks);
}
static microsal::result notify_flush(microsal::active_traits::condvar_handle_t* cv) noexcept
{
    if (++broadcast_calls <= failed_broadcasts)
    {
        // A broadcast can fail after waking a subset of the waiters.
        (void)osal_condvar_notify_one(cv);
        return microsal::error_code::out_of_resources;
    }
    return osal_condvar_notify_all(cv);
}
#define osal_semaphore_take wait_for_work
#define osal_condvar_wait wait_for_flush
#define osal_condvar_notify_all notify_flush
#define osal_semaphore_give count_worker_wakes
#include "../src/common/emulated_work_queue.inl"
#undef osal_semaphore_give
#undef osal_semaphore_take
#undef osal_condvar_wait
#undef osal_condvar_notify_all
#undef osal_work_queue_create
#undef osal_work_queue_destroy
#undef osal_work_queue_submit
#undef osal_work_queue_submit_from_isr
#undef osal_work_queue_flush
#undef osal_work_queue_cancel_all
#undef osal_work_queue_pending

using namespace std::chrono_literals;

TEST_CASE("emulated condvar: consecutive notify_one selects distinct registered waiters")
{
    microsal::active_traits::condvar_handle_t cv{};
    microsal::active_traits::mutex_handle_t   mutex{};
    REQUIRE(test_condvar_create(&cv).ok());
    REQUIRE(osal_mutex_create(&mutex, false).ok());
    std::atomic<unsigned> awakened{0};
    const auto            wait = [&]
    {
        osal_mutex_lock(&mutex, microsal::WAIT_FOREVER);
        if (test_condvar_wait(&cv, &mutex, 2000).ok())
        {
            awakened.fetch_add(1);
        }
        osal_mutex_unlock(&mutex);
    };
    std::thread first(wait);
    std::thread second(wait);
    auto*       object     = static_cast<emulated_condvar_obj*>(cv.native);
    const auto  deadline   = std::chrono::steady_clock::now() + 1s;
    bool        registered = false;
    while (std::chrono::steady_clock::now() < deadline)
    {
        osal_mutex_lock(&object->guard, microsal::WAIT_FOREVER);
        registered = std::ranges::count_if(object->waiters, [](const auto& waiter) { return waiter.in_use; }) == 2;
        osal_mutex_unlock(&object->guard);
        if (registered)
        {
            break;
        }
        std::this_thread::yield();
    }
    CHECK(registered);
    osal_mutex_lock(&mutex, microsal::WAIT_FOREVER);
    fail_notification = true;
    CHECK_FALSE(test_condvar_notify_one(&cv).ok());
    fail_notification = false;
    CHECK(test_condvar_notify_one(&cv).ok());
    CHECK(test_condvar_notify_one(&cv).ok());
    osal_mutex_unlock(&mutex);
    first.join();
    second.join();
    CHECK(awakened.load() == 2U);
    CHECK(test_condvar_destroy(&cv).ok());
    CHECK(osal_mutex_destroy(&mutex).ok());
}

TEST_CASE("emulated work queue: concurrent cancellation cannot consume new submission wakeups")
{
    microsal::active_traits::work_queue_handle_t queue{};
    REQUIRE(test_work_queue_create(&queue, nullptr, 0, 16, "emu-cancel").ok());
    std::atomic<unsigned> executed{0};
    const auto            work = [](void* arg) { static_cast<std::atomic<unsigned>*>(arg)->fetch_add(1); };
    std::thread           canceller(
        [&]
        {
            for (unsigned i = 0; i < 2000; ++i)
            {
                test_work_queue_cancel_all(&queue);
                std::this_thread::yield();
            }
        });
    for (unsigned i = 0; i < 2000; ++i)
    {
        (void)test_work_queue_submit(&queue, work, &executed);
        std::this_thread::yield();
    }
    canceller.join();
    CHECK(test_work_queue_cancel_all(&queue).ok());
    std::atomic<unsigned> sentinel{0};
    REQUIRE(test_work_queue_submit(&queue, work, &sentinel).ok());
    CHECK(test_work_queue_flush(&queue, 2000).ok());
    CHECK(sentinel.load() == 1U);
    CHECK(test_work_queue_destroy(&queue).ok());
}

TEST_CASE("emulated condvar: guard contention respects the wait budget and preserves caller ownership")
{
    microsal::active_traits::condvar_handle_t cv{};
    microsal::active_traits::mutex_handle_t   mutex{};
    REQUIRE(test_condvar_create(&cv).ok());
    REQUIRE(osal_mutex_create(&mutex, false).ok());
    auto* object = static_cast<emulated_condvar_obj*>(cv.native);
    REQUIRE(osal_mutex_lock(&object->guard, microsal::WAIT_FOREVER).ok());

    microsal::result  poll{};
    microsal::result  finite{};
    microsal::result  released{};
    std::atomic<bool> done{false};
    std::thread       contender(
        [&]
        {
            if (osal_mutex_lock(&mutex, microsal::WAIT_FOREVER).ok())
            {
                poll     = test_condvar_wait(&cv, &mutex, microsal::NO_WAIT);
                finite   = test_condvar_wait(&cv, &mutex, 10U);
                released = osal_mutex_unlock(&mutex);
            }
            done.store(true);
        });
    const auto limit = std::chrono::steady_clock::now() + 2s;
    while (!done.load() && std::chrono::steady_clock::now() < limit)
    {
        std::this_thread::sleep_for(1ms);
    }
    const bool finished_under_contention = done.load();
    CHECK(osal_mutex_unlock(&object->guard).ok());
    contender.join();
    CHECK(finished_under_contention);
    CHECK(poll == microsal::error_code::would_block);
    CHECK(finite == microsal::error_code::timeout);
    CHECK(released.ok());
    CHECK(std::ranges::none_of(object->waiters, [](const auto& waiter) { return waiter.in_use; }));
    CHECK(test_condvar_destroy(&cv).ok());
    CHECK(osal_mutex_destroy(&mutex).ok());
}

TEST_CASE("cancellation retries a partial broadcast without waiting for another submission")
{
    microsal::active_traits::work_queue_handle_t queue{};
    pause_worker = true;
    REQUIRE(test_work_queue_create(&queue, nullptr, 0, 1U, "cancel").ok());
    REQUIRE(test_work_queue_submit(&queue, [](void*) {}, nullptr).ok());
    registered_flushers = 0;
    std::atomic<unsigned> finished{};
    const auto            flush = [&]
    {
        track_flush = true;
        if (test_work_queue_flush(&queue, microsal::WAIT_FOREVER).ok())
            ++finished;
    };
    std::thread first(flush), second(flush);
    const auto  deadline = std::chrono::steady_clock::now() + 2s;
    while (registered_flushers.load() < 2 && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    CHECK(registered_flushers.load() == 2);
    broadcast_calls   = 0;
    failed_broadcasts = 1;
    CHECK(test_work_queue_cancel_all(&queue).ok());
    failed_broadcasts = 0;
    CHECK(broadcast_calls == 2);
    CHECK(test_work_queue_cancel_all(&queue).ok());
    CHECK(broadcast_calls == 2);
    const auto end = std::chrono::steady_clock::now() + 2s;
    while (finished.load() < 2 && std::chrono::steady_clock::now() < end)
        std::this_thread::yield();
    CHECK(finished.load() == 2);
    // Rescue a stranded waiter on regression so the test can report the failure.
    if (finished.load() < 2)
        (void)osal_condvar_notify_all(&static_cast<emulated_wq_obj*>(queue.native)->flush_cv);
    first.join();
    second.join();
    pause_worker = false;
    CHECK(test_work_queue_destroy(&queue).ok());
}

extern "C" void osal_on_sync_failure(const char*, microsal::error_code code) noexcept
{
    if (failed_broadcasts == 2)
        _exit(code == microsal::error_code::out_of_resources && broadcast_calls == 2 ? 42 : 43);
}

TEST_CASE("persistent cancellation broadcast failure transfers control to platform recovery")
{
    const auto child = fork();
    REQUIRE(child >= 0);
    if (child == 0)
    {
        // Model a registered flush and one queued item without starting a thread after fork.
        emulated_wq_obj                              queue{};
        microsal::active_traits::work_queue_handle_t handle{};
        handle.native = &queue;
        if (!osal_mutex_create(&queue.mtx, false).ok() || !osal_condvar_create(&queue.flush_cv).ok())
            _exit(44);
        queue.count              = 1;
        queue.progress.submitted = 1;
        queue.flush_distance     = 1;
        broadcast_calls          = 0;
        failed_broadcasts        = 2;
        (void)test_work_queue_cancel_all(&handle);
        _exit(45);
    }
    int status{};
    REQUIRE(waitpid(child, &status, 0) == child);
    REQUIRE(WIFEXITED(status));
    CHECK(WEXITSTATUS(status) == 42);
}

TEST_CASE("work queue wakes flushers only at the earliest registered snapshot")
{
    work_queue_progress progress{32U, 0U};
    unsigned            distance{};
    progress.register_flush(distance, 32U);
    for (unsigned pending = 31U; pending > 0U; --pending)
        CHECK_FALSE(progress.complete(pending, distance));
    CHECK(progress.complete(0U, distance));
    CHECK(distance == 0U);

    progress.submitted += 5U;
    progress.register_flush(distance, 2U);
    progress.register_flush(distance, 5U);
    CHECK_FALSE(progress.complete(4U, distance));
    CHECK(progress.complete(3U, distance));
    CHECK_FALSE(progress.reached(progress.submitted));
    progress.register_flush(distance, 3U);
    CHECK_FALSE(progress.cancel(2U));
    CHECK(progress.complete(0U, distance));
    CHECK(progress.reached(progress.submitted));
}

TEST_CASE("work queue progress: cancellation, sequence rollover and later submissions")
{
    work_queue_progress progress{UINT64_MAX, UINT64_MAX - 3U};
    const auto          target = progress.submitted;
    CHECK_FALSE(progress.cancel(2U));  // One callback is still active.
    CHECK_FALSE(progress.reached(target));
    ++progress.submitted;
    unsigned distance{};
    progress.register_flush(distance, target - progress.retired);
    CHECK(progress.complete(1U, distance));
    CHECK(progress.reached(target));
    CHECK_FALSE(progress.reached(progress.submitted));
    CHECK(progress.cancel(1U));
    CHECK(progress.reached(target));
    CHECK(progress.reached(progress.submitted));
}

TEST_CASE("emulated work queue: one wake covers a burst including cancellation and refill")
{
    struct context
    {
        microsal::semaphore   entered{microsal::semaphore_type::binary, 0U};
        microsal::semaphore   resume{microsal::semaphore_type::binary, 0U};
        std::atomic<unsigned> calls{};
    } ctx;
    microsal::active_traits::work_queue_handle_t queue{};
    REQUIRE(test_work_queue_create(&queue, nullptr, 0, 7U, "burst").ok());
    wake_posts.store(0);
    REQUIRE(test_work_queue_submit(
                &queue,
                [](void* arg)
                {
                    auto& state = *static_cast<context*>(arg);
                    (void)state.entered.checked_give();
                    (void)state.resume.checked_take(5s);
                },
                &ctx)
                .ok());
    REQUIRE(ctx.entered.checked_take(2s).ok());
    const auto count = [](void* arg) { ++static_cast<context*>(arg)->calls; };
    for (unsigned round = 0; round < 2U; ++round)
    {
        if (round)
        {
            CHECK(test_work_queue_cancel_all(&queue).ok());
        }
        for (unsigned i = 0; i < 7U; ++i)
        {
            CHECK(test_work_queue_submit(&queue, count, &ctx).ok());
        }
        CHECK(test_work_queue_submit(&queue, count, &ctx) == microsal::error_code::overflow);
    }
    CHECK(wake_posts.load() == 1U);
    CHECK(ctx.resume.checked_give().ok());
    CHECK(test_work_queue_flush(&queue, 2000).ok());
    CHECK(ctx.calls.load() == 7U);
    CHECK(test_work_queue_destroy(&queue).ok());
}

static microsal::result broadcast(microsal::active_traits::condvar_handle_t* cv) noexcept
{
    return fail_notification ? microsal::result{microsal::error_code::unknown} : osal_condvar_notify_all(cv);
}
#define osal_condvar_notify_all broadcast
#define osal_rwlock_create test_rwlock_create
#define osal_rwlock_destroy test_rwlock_destroy
#define osal_rwlock_read_lock test_rwlock_read_lock
#define osal_rwlock_read_unlock test_rwlock_read_unlock
#define osal_rwlock_write_lock test_rwlock_write_lock
#define osal_rwlock_write_unlock test_rwlock_write_unlock
#define osal_barrier_create test_barrier_create
#define osal_barrier_destroy test_barrier_destroy
#define osal_barrier_wait test_barrier_wait
#include "../src/common/emulated_rwlock.inl"
#include "../src/common/emulated_barrier.inl"
#undef osal_barrier_wait
#undef osal_barrier_destroy
#undef osal_barrier_create
#undef osal_rwlock_write_unlock
#undef osal_rwlock_write_lock
#undef osal_rwlock_read_unlock
#undef osal_rwlock_read_lock
#undef osal_rwlock_destroy
#undef osal_rwlock_create
#undef osal_condvar_notify_all

TEST_CASE("failed broadcasts preserve ownership and barrier generation")
{
    microsal::active_traits::rwlock_handle_t rw{};
    REQUIRE(test_rwlock_create(&rw).ok());
    REQUIRE(test_rwlock_read_lock(&rw, microsal::NO_WAIT).ok());
    fail_notification = true;
    CHECK_FALSE(test_rwlock_read_unlock(&rw).ok());
    fail_notification = false;
    REQUIRE(test_rwlock_read_unlock(&rw).ok());
    REQUIRE(test_rwlock_write_lock(&rw, microsal::NO_WAIT).ok());
    fail_notification = true;
    CHECK_FALSE(test_rwlock_write_unlock(&rw).ok());
    fail_notification = false;
    REQUIRE(test_rwlock_write_unlock(&rw).ok());
    CHECK(test_rwlock_destroy(&rw).ok());

    microsal::active_traits::barrier_handle_t barrier{};
    REQUIRE(test_barrier_create(&barrier, 1).ok());
    fail_notification = true;
    CHECK(test_barrier_wait(&barrier).code() == microsal::error_code::unknown);
    fail_notification = false;
    CHECK(static_cast<emulated_barrier_obj*>(barrier.native)->generation == 0);
    CHECK(test_barrier_wait(&barrier).code() == microsal::error_code::barrier_serial);
    CHECK(test_barrier_destroy(&barrier).ok());
}

// Force a partially occupied last bitmap word even on 64-bit hosts.
#ifdef OSAL_EVENT_FLAGS_MAX_WAITERS
#undef OSAL_EVENT_FLAGS_MAX_WAITERS
#endif
#define OSAL_EVENT_FLAGS_MAX_WAITERS 65U
#define osal_event_flags_get test_flags_get
#define osal_event_flags_create test_flags_create
#define osal_event_flags_destroy test_flags_destroy
#define osal_event_flags_set test_flags_set
#define osal_event_flags_clear test_flags_clear
#define osal_event_flags_wait_any test_flags_wait_any
#define osal_event_flags_wait_all test_flags_wait_all
#define osal_event_flags_set_isr test_flags_set_isr
#include "../src/common/emulated_event_flags.inl"
#undef osal_event_flags_get
#undef osal_event_flags_create
#undef osal_event_flags_destroy
#undef osal_event_flags_set
#undef osal_event_flags_clear
#undef osal_event_flags_wait_any
#undef osal_event_flags_wait_all
#undef osal_event_flags_set_isr

TEST_CASE("event bitmap wakes a lone waiter in the final word")
{
    microsal::active_traits::event_flags_handle_t handle{};
    REQUIRE(test_flags_create(&handle).ok());
    auto* flags    = static_cast<emu_ef_obj*>(handle.native);
    auto& last     = flags->waiters[64];
    last.wait_bits = 1U;
    last.in_use    = true;
    emu_ef_mark_waiter_active(flags, 64);
    for (bool isr : {false, true})
    {
        REQUIRE(emu_ef_wake_matching_common(flags, 1U, isr).ok());
        CHECK(osal_semaphore_try_take(&last.sem).ok());
        last.wake_pending = false;
    }
    emu_ef_mark_waiter_inactive(flags, 64);
    CHECK(emu_ef_wake_matching_common(flags, 1U, false).ok());
    CHECK_FALSE(osal_semaphore_try_take(&last.sem).ok());
    last.in_use = false;
    CHECK(test_flags_destroy(&handle).ok());
}

TEST_CASE("framed messages cross the ring boundary at every header position")
{
    microsal::message_buffer<17> buffer;
    REQUIRE(buffer.valid());
    std::uint8_t input[9]{};
    std::uint8_t output[9]{};
    for (unsigned i = 0; i < 36; ++i)
    {
        // Advance by eleven bytes with the default header in an 18-byte ring.
        for (unsigned j = 0; j < 9; ++j)
            input[j] = static_cast<std::uint8_t>(i + j);
        REQUIRE(buffer.try_send(input, sizeof input));
        CHECK(buffer.next_message_size() == sizeof input);
        REQUIRE(buffer.try_receive(output, sizeof output) == sizeof input);
        for (unsigned j = 0; j < 9; ++j)
            CHECK(output[j] == input[j]);
    }
}
