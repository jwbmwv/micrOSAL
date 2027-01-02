// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include <microsal/microsal.hpp>
#include <microsal/osal_c.h>
#include <atomic>
#include <cerrno>
#include <pthread.h>
#include <semaphore.h>
#include <thread>
#include <sys/wait.h>
#include <unistd.h>

// Use asm labels for the GNU linker symbols without reserving C++ identifiers.
static bool fail_on_countdown(unsigned& count) noexcept
{
    if (count == 0U)
    {
        return false;
    }
    return --count == 0U;
}

static thread_local unsigned destroy_countdown{};
static thread_local int      poll_error{};
static thread_local unsigned fail_post{};
extern "C" int               fault_real_sem_post(sem_t*) asm("__real_sem_post");
extern "C" int               fault_real_sem_destroy(sem_t*) asm("__real_sem_destroy");
extern "C" int               fault_wrap_sem_post(sem_t* s) asm("__wrap_sem_post");
extern "C" int               fault_wrap_sem_post(sem_t* s)
{
    if (fail_post)
    {
        --fail_post;
        errno = EOVERFLOW;
        return -1;
    }
    return fault_real_sem_post(s);
}
static thread_local unsigned fail_init_at{}, creations{}, destructions{};
extern "C" int               fault_real_sem_init(sem_t*, int, unsigned) asm("__real_sem_init");
extern "C" int               fault_wrap_sem_init(sem_t* sem, int shared, unsigned value) asm("__wrap_sem_init");
extern "C" int               fault_wrap_sem_init(sem_t* sem, int shared, unsigned value)
{
    if (++creations == fail_init_at)
    {
        errno = ENOSPC;
        return -1;
    }
    return fault_real_sem_init(sem, shared, value);
}
extern "C" int fault_wrap_sem_destroy(sem_t* s) asm("__wrap_sem_destroy");
extern "C" int fault_wrap_sem_destroy(sem_t* s)
{
    if (fail_on_countdown(destroy_countdown))
    {
        errno = EBUSY;
        return -1;
    }
    ++destructions;
    return fault_real_sem_destroy(s);
}

TEST_CASE("failed semaphore close retains ownership")
{
    microsal::semaphore s{microsal::semaphore_type::binary, 0};
    REQUIRE(s.valid());
    destroy_countdown = 1;
    CHECK_FALSE(s.close().ok());
    CHECK(s.valid());
    CHECK(s.close().ok());
    CHECK_FALSE(s.valid());
}

TEST_CASE("failed pool post retains block for retry")
{
    std::uint64_t         buffer{};
    microsal::memory_pool pool{&buffer, sizeof buffer, sizeof buffer, 1};
    auto*                 block = pool.allocate();
    REQUIRE(block != nullptr);
    fail_post = true;
    REQUIRE_FALSE(pool.deallocate(block).ok());
    CHECK(pool.available() == 0);
    CHECK(pool.allocate() == nullptr);
    REQUIRE(pool.deallocate(block).ok());
    CHECK(pool.available() == 1);
    REQUIRE(pool.allocate() == block);
    CHECK(pool.deallocate(block).ok());
}

TEST_CASE("shared primitive teardown can retry after child failure")
{
    std::uint64_t                                 buffer{};
    microsal::active_traits::memory_pool_handle_t pool{};
    REQUIRE(osal_memory_pool_create(&pool, &buffer, sizeof buffer, sizeof buffer, 1, nullptr).ok());
    destroy_countdown = 1;
    CHECK_FALSE(osal_memory_pool_destroy(&pool).ok());
    CHECK(pool.native != nullptr);
    CHECK(osal_memory_pool_destroy(&pool).ok());
    microsal::active_traits::event_flags_handle_t flags{};
    REQUIRE(osal_event_flags_create(&flags).ok());
    destroy_countdown = 2;
    CHECK_FALSE(osal_event_flags_destroy(&flags).ok());
    CHECK(flags.native != nullptr);
    CHECK(osal_event_flags_destroy(&flags).ok());
}

static std::atomic<int>  wakes{};
static std::atomic<bool> changed{};
extern "C" int           fault_real_pthread_cond_timedwait(pthread_cond_t*, pthread_mutex_t*,
                                                           const timespec*) asm("__real_pthread_cond_timedwait");
extern "C" int           fault_wrap_pthread_cond_timedwait(pthread_cond_t* c, pthread_mutex_t* m,
                                                           const timespec* d) asm("__wrap_pthread_cond_timedwait");
extern "C" int           fault_wrap_pthread_cond_timedwait(pthread_cond_t* c, pthread_mutex_t* m, const timespec* d)
{
    static timespec first{};
    if (wakes > 0)
    {
        if (wakes == 5)
            first = *d;
        if (first.tv_sec != d->tv_sec || first.tv_nsec != d->tv_nsec)
            changed = true;
        --wakes;
        return 0;
    }
    return fault_real_pthread_cond_timedwait(c, m, d);
}
#ifdef TEST_POSIX_TIMER
TEST_CASE("spurious timer wakes preserve the absolute deadline")
{
    std::atomic<bool> fired{};
    microsal::timer   timer{[](void* arg) { *static_cast<std::atomic<bool>*>(arg) = true; }, &fired,
                          microsal::milliseconds{20}};
    wakes = 5;
    REQUIRE(timer.start().ok());
    while (!fired)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(wakes.load() == 0);
    CHECK_FALSE(changed.load());
}
#endif

TEST_CASE("buffer teardown retries after the first semaphore was released")
{
    unsigned char                                   storage[128]{};
    microsal::active_traits::stream_buffer_handle_t stream{};
    REQUIRE(osal_stream_buffer_create(&stream, storage, sizeof storage, 1).ok());
    destroy_countdown = 2;
    CHECK_FALSE(osal_stream_buffer_destroy(&stream).ok());
    CHECK(stream.native != nullptr);
    CHECK(osal_stream_buffer_destroy(&stream).ok());
    microsal::active_traits::message_buffer_handle_t message{};
    REQUIRE(osal_message_buffer_create(&message, storage, sizeof storage).ok());
    destroy_countdown = 2;
    CHECK_FALSE(osal_message_buffer_destroy(&message).ok());
    CHECK(message.native != nullptr);
    CHECK(osal_message_buffer_destroy(&message).ok());
}

static thread_local unsigned lock_countdown{};
static thread_local bool     fail_try{};
static std::atomic<bool>     waiting{};
extern "C" int               fault_real_pthread_mutex_lock(pthread_mutex_t*) asm("__real_pthread_mutex_lock");
extern "C" int               fault_real_pthread_mutex_trylock(pthread_mutex_t*) asm("__real_pthread_mutex_trylock");
extern "C" int               fault_real_sem_wait(sem_t*) asm("__real_sem_wait");
extern "C" int               fault_wrap_pthread_mutex_lock(pthread_mutex_t* m) asm("__wrap_pthread_mutex_lock");
extern "C" int               fault_wrap_pthread_mutex_lock(pthread_mutex_t* m)
{
    if (fail_on_countdown(lock_countdown))
        return EINVAL;
    return fault_real_pthread_mutex_lock(m);
}
static std::atomic<bool> permit_reserved{}, sleeper_blocked{};
static thread_local bool pause_guard{}, observe_empty{}, fail_release{};
extern "C" int           fault_real_sem_trywait(sem_t*) asm("__real_sem_trywait");
extern "C" int           fault_wrap_sem_trywait(sem_t* sem) asm("__wrap_sem_trywait");
extern "C" int           fault_wrap_sem_trywait(sem_t* sem)
{
    if (poll_error)
    {
        errno      = poll_error;
        poll_error = 0;
        return -1;
    }
    const int rc = fault_real_sem_trywait(sem);
    if (observe_empty && rc != 0 && errno == EAGAIN)
    {
        sleeper_blocked = true;
    }
    return rc;
}
extern "C" int fault_real_pthread_mutex_unlock(pthread_mutex_t*) asm("__real_pthread_mutex_unlock");
extern "C" int fault_wrap_pthread_mutex_unlock(pthread_mutex_t* mutex) asm("__wrap_pthread_mutex_unlock");
extern "C" int fault_wrap_pthread_mutex_unlock(pthread_mutex_t* mutex)
{
    if (fail_release)
    {
        fail_release = false;
        return EPERM;
    }
    return fault_real_pthread_mutex_unlock(mutex);
}
extern "C" int fault_wrap_pthread_mutex_trylock(pthread_mutex_t* m) asm("__wrap_pthread_mutex_trylock");
extern "C" int fault_wrap_pthread_mutex_trylock(pthread_mutex_t* m)
{
    if (pause_guard)
    {
        pause_guard     = false;
        permit_reserved = true;
        while (!sleeper_blocked.load())
            std::this_thread::yield();
        return EINVAL;
    }
    if (fail_try)
    {
        fail_try = false;
        return EINVAL;
    }
    return fault_real_pthread_mutex_trylock(m);
}
extern "C" int fault_wrap_sem_wait(sem_t* s) asm("__wrap_sem_wait");
extern "C" int fault_wrap_sem_wait(sem_t* s)
{
    waiting = true;
    return fault_real_sem_wait(s);
}

TEST_CASE("pool retains exactly one permit across guard and rollback failures")
{
    std::uint64_t         buffer{};
    microsal::memory_pool pool{&buffer, sizeof buffer, sizeof buffer, 1};
    for (unsigned failures : {0U, 1U, 2U})
    {
        fail_try          = true;
        fail_post         = failures;
        auto*      first  = pool.allocate_for(microsal::milliseconds{500});
        const auto unused = fail_post;
        fail_post         = 0;
        CHECK_FALSE(fail_try);
        CHECK(unused == 0);
        CHECK(first == nullptr);
        CHECK(pool.available() == 1);
        REQUIRE(pool.allocate() == &buffer);
        CHECK(pool.allocate() == nullptr);
        REQUIRE(pool.deallocate(&buffer).ok());
    }
    fail_try          = true;
    fail_post         = 1;
    auto*      first  = pool.allocate();
    const auto unused = fail_post;
    fail_post         = 0;
    CHECK(first == nullptr);
    CHECK(unused == 1);
    REQUIRE(pool.allocate() == &buffer);
    REQUIRE(pool.deallocate(&buffer).ok());
}

TEST_CASE("event mutation stops on guard acquisition failure")
{
    microsal::event_flags flags;
    lock_countdown = 1;
    CHECK_FALSE(flags.set(1).ok());
    CHECK(flags.get() == 0);
    REQUIRE(flags.set(1).ok());
    lock_countdown = 1;
    CHECK_FALSE(flags.clear(1).ok());
    CHECK(flags.get() == 1);
}

TEST_CASE("event waiters recover from failed notification and relock")
{
    microsal::event_flags flags;
    for (bool relock_failure : {false, true, false})
    {
        waiting             = false;
        bool        success = false;
        std::thread waiter(
            [&]
            {
                if (relock_failure)
                    lock_countdown = 2;
                success = flags.wait_any(1, nullptr, true).ok();
            });
        while (!waiting.load())
            std::this_thread::yield();
        fail_post          = 1;
        const auto failed  = flags.set(1);
        const auto retried = flags.set(1);
        waiter.join();
        CHECK_FALSE(failed.ok());
        CHECK(retried.ok());
        CHECK(success == !relock_failure);
        CHECK(flags.get() == (relock_failure ? 1U : 0U));
        REQUIRE(flags.clear(1).ok());
    }
}

TEST_CASE("sleeping pool allocators reclaim a permit without another native post")
{
    for (const microsal::tick_t timeout : {microsal::tick_t{1000}, microsal::WAIT_FOREVER})
    {
        std::uint64_t                                 buffer{};
        microsal::active_traits::memory_pool_handle_t pool{};
        REQUIRE(osal_memory_pool_create(&pool, &buffer, sizeof buffer, sizeof buffer, 1, nullptr).ok());
        permit_reserved         = false;
        sleeper_blocked         = false;
        bool        rolled_back = false;
        std::thread reserver(
            [&]
            {
                pause_guard = true;
                fail_post   = 2;
                rolled_back = osal_memory_pool_allocate_timed(&pool, 1000) == nullptr && fail_post == 0;
            });
        while (!permit_reserved.load())
            std::this_thread::yield();
        observe_empty = true;
        auto* block   = osal_memory_pool_allocate_timed(&pool, timeout);
        observe_empty = false;
        reserver.join();
        CHECK(rolled_back);
        CHECK(block == &buffer);
        CHECK(osal_memory_pool_allocate(&pool) == nullptr);
        CHECK(osal_memory_pool_deallocate(&pool, block).ok());
        CHECK(osal_memory_pool_destroy(&pool).ok());
    }
}

TEST_CASE("checked semaphore polls distinguish empty from invalid and unexpected failures")
{
    microsal::semaphore sem{microsal::semaphore_type::binary, 0};
    REQUIRE(sem.valid());
    CHECK(sem.checked_take(microsal::milliseconds{0}) == microsal::error_code::would_block);
    REQUIRE(sem.checked_give().ok());
    for (const int ms : {0, 20})
    {
        poll_error = EINVAL;
        CHECK(sem.checked_take(microsal::milliseconds{ms}) == microsal::error_code::invalid_argument);
        poll_error = EIO;
        CHECK(sem.checked_take(microsal::milliseconds{ms}) == microsal::error_code::unknown);
    }
    CHECK(sem.checked_take(microsal::milliseconds{0}).ok());
}

static thread_local bool fail_native_destroy{};
extern "C" int           fault_real_pthread_cond_destroy(pthread_cond_t*) asm("__real_pthread_cond_destroy");
extern "C" int           fault_real_pthread_barrier_destroy(pthread_barrier_t*) asm("__real_pthread_barrier_destroy");
extern "C" int           fault_real_pthread_rwlock_destroy(pthread_rwlock_t*) asm("__real_pthread_rwlock_destroy");
extern "C" int           fault_wrap_pthread_cond_destroy(pthread_cond_t* object) asm("__wrap_pthread_cond_destroy");
extern "C" int           fault_wrap_pthread_cond_destroy(pthread_cond_t* object)
{
    return fail_native_destroy ? EBUSY : fault_real_pthread_cond_destroy(object);
}
extern "C" int fault_wrap_pthread_barrier_destroy(pthread_barrier_t* object) asm("__wrap_pthread_barrier_destroy");
extern "C" int fault_wrap_pthread_barrier_destroy(pthread_barrier_t* object)
{
    return fail_native_destroy ? EBUSY : fault_real_pthread_barrier_destroy(object);
}
extern "C" int fault_wrap_pthread_rwlock_destroy(pthread_rwlock_t* object) asm("__wrap_pthread_rwlock_destroy");
extern "C" int fault_wrap_pthread_rwlock_destroy(pthread_rwlock_t* object)
{
    return fail_native_destroy ? EBUSY : fault_real_pthread_rwlock_destroy(object);
}

TEST_CASE("C notification teardown blocks reuse until a failed child destroy is retried")
{
    osal_notification_handle note{};
    std::uint32_t            value{};
    std::uint8_t             pending{};
    REQUIRE(osal_c_notification_create(&note, &value, &pending, 1) == OSAL_OK);
    fail_native_destroy = true;
    const auto status   = osal_c_notification_destroy(&note);
    fail_native_destroy = false;
    CHECK(status == OSAL_WOULD_BLOCK);
    CHECK(note.condvar.native != nullptr);
    CHECK(note.mutex.native != nullptr);
    CHECK(osal_c_notification_notify(&note, 1, OSAL_NOTIFICATION_OVERWRITE, 0) == OSAL_NOT_INITIALIZED);
    CHECK(osal_c_notification_create(&note, &value, &pending, 1) == OSAL_ALREADY_EXISTS);
    CHECK(osal_c_notification_destroy(&note) == OSAL_OK);
    CHECK(note.mutex.native == nullptr);
    CHECK(note.condvar.native == nullptr);
}

TEST_CASE("composite close retains ownership and releases each child at most once")
{
    const auto check_retry = [](auto& object, unsigned child)
    {
        REQUIRE(object.valid());
        const auto before   = destructions;
        destroy_countdown   = child;
        fail_native_destroy = child == 0;
        const auto failed   = object.close();
        fail_native_destroy = false;
        destroy_countdown   = 0;
        CHECK(failed == microsal::error_code::would_block);
        CHECK(object.valid());
        REQUIRE(object.close().ok());
        CHECK_FALSE(object.valid());
        CHECK(object.close().ok());
        return destructions - before;
    };

    // Exceed the default pool capacity to expose leaked control slots.
    std::uint64_t storage{};
    for (unsigned i = 0; i < 10; ++i)
    {
        microsal::memory_pool pool{&storage, sizeof storage, sizeof storage, 1};
        CHECK(check_retry(pool, 1) == 1);
    }
    microsal::event_flags        flags;
    microsal::stream_buffer<32>  stream;
    microsal::message_buffer<32> message;
    microsal::rwlock             rw;
    microsal::condvar            cv;
    microsal::barrier            barrier{1};
    CHECK(check_retry(flags, 1) >= 1);
    CHECK(check_retry(stream, 2) == 2);
    CHECK(check_retry(message, 2) == 2);
    CHECK(check_retry(rw, 0) == 0);
    CHECK(check_retry(cv, 0) == 0);
    CHECK(check_retry(barrier, 0) == 0);
}

static thread_local bool     fail_rw_acquire{}, fail_rw_release{};
static thread_local unsigned unlock_calls{};
extern "C" int               fault_real_pthread_rwlock_rdlock(pthread_rwlock_t*) asm("__real_pthread_rwlock_rdlock");
extern "C" int               fault_real_pthread_rwlock_wrlock(pthread_rwlock_t*) asm("__real_pthread_rwlock_wrlock");
extern "C" int               fault_real_pthread_rwlock_unlock(pthread_rwlock_t*) asm("__real_pthread_rwlock_unlock");
extern "C" int               fault_wrap_pthread_rwlock_rdlock(pthread_rwlock_t* rw) asm("__wrap_pthread_rwlock_rdlock");
extern "C" int               fault_wrap_pthread_rwlock_rdlock(pthread_rwlock_t* rw)
{
    return fail_rw_acquire ? EAGAIN : fault_real_pthread_rwlock_rdlock(rw);
}
extern "C" int fault_wrap_pthread_rwlock_wrlock(pthread_rwlock_t* rw) asm("__wrap_pthread_rwlock_wrlock");
extern "C" int fault_wrap_pthread_rwlock_wrlock(pthread_rwlock_t* rw)
{
    return fail_rw_acquire ? EDEADLK : fault_real_pthread_rwlock_wrlock(rw);
}
extern "C" int fault_wrap_pthread_rwlock_unlock(pthread_rwlock_t* rw) asm("__wrap_pthread_rwlock_unlock");
extern "C" int fault_wrap_pthread_rwlock_unlock(pthread_rwlock_t* rw)
{
    ++unlock_calls;
    if (fail_rw_acquire || fail_rw_release)
        return EPERM;
    return fault_real_pthread_rwlock_unlock(rw);
}

static bool     intercept_failure{};
static bool     entered_guard{};
static bool     expect_fatal{};
extern "C" void osal_on_fatal(const char* reason) noexcept
{
    if (expect_fatal && reason)
        _exit(42);
    std::abort();
}
extern "C" void osal_on_sync_failure(const char* operation, microsal::error_code code) noexcept
{
    if (fail_rw_acquire || fail_rw_release)
    {
        const bool expected =
            fail_rw_acquire ? !entered_guard && unlock_calls == 0 : entered_guard && unlock_calls == 1;
        _exit(expected && code == microsal::error_code::unknown ? 42 : 43);
    }
    if (intercept_failure)
    {
        _exit(operation && code == microsal::error_code::not_owner ? 42 : 43);
    }
}

template<class Operation>
static void check_recovery(Operation operation)
{
    const auto child = fork();
    REQUIRE(child >= 0);
    if (child == 0)
    {
        operation();
        _exit(44);
    }
    int status{};
    REQUIRE(waitpid(child, &status, 0) == child);
    REQUIRE(WIFEXITED(status));
    CHECK(WEXITSTATUS(status) == 42);
}

TEST_CASE("platform recovery receives uncertain ownership without replaying an unlock")
{
    check_recovery(
        []
        {
            microsal::event_flags flags;
            intercept_failure = true;
            fail_release      = true;
            (void)flags.clear(1);
        });
}

TEST_CASE("pool destructor cannot silently discard a failed close")
{
    check_recovery(
        []
        {
            std::uint64_t         storage{};
            microsal::memory_pool pool{&storage, sizeof storage, sizeof storage, 1};
            expect_fatal      = true;
            destroy_countdown = 1;
        });
}

TEST_CASE("mandatory rwlock guards fail before entry and never replay a release")
{
    for (bool write : {false, true})
    {
        for (bool acquire : {false, true})
        {
            check_recovery(
                [=]
                {
                    microsal::rwlock rw;
                    unlock_calls    = 0;
                    fail_rw_acquire = acquire;
                    fail_rw_release = !acquire;
                    if (write)
                    {
                        microsal::rwlock::write_guard guard{rw};
                        entered_guard = true;
                    }
                    else
                    {
                        microsal::rwlock::read_guard guard{rw};
                        entered_guard = true;
                    }
                });
        }
    }
}

TEST_CASE("mandatory acquisition retries transient failure once")
{
    unsigned attempts = 0;
    microsal::detail::require_sync("test acquisition",
                                   [&]() noexcept -> microsal::result
                                   {
                                       if (++attempts == 1)
                                           return microsal::error_code::would_block;
                                       return microsal::ok();
                                   });
    CHECK(attempts == 2);
}

TEST_CASE("buffer creation releases only initialized semaphores and stops at first failure")
{
    unsigned char storage[32]{};
    for (unsigned failed : {1U, 2U})
    {
        for (bool message : {true, false})
        {
            microsal::active_traits::stream_buffer_handle_t  stream{};
            microsal::active_traits::message_buffer_handle_t framed{};
            creations = destructions = 0;
            fail_init_at             = failed;
            const auto status        = message ? osal_message_buffer_create(&framed, storage, 31)
                                               : osal_stream_buffer_create(&stream, storage, 31, 1);
            fail_init_at             = 0;
            CHECK_FALSE(status.ok());
            CHECK(creations == failed);
            CHECK(destructions == failed - 1U);
        }
    }
}

TEST_CASE("byte rings reject capacities that cannot hold the sentinel")
{
    unsigned char                                    storage{};
    microsal::active_traits::message_buffer_handle_t message{};
    microsal::active_traits::stream_buffer_handle_t  stream{};
    CHECK(osal_message_buffer_create(&message, &storage, SIZE_MAX).code() == microsal::error_code::invalid_argument);
    CHECK(osal_stream_buffer_create(&stream, &storage, SIZE_MAX, 1).code() == microsal::error_code::invalid_argument);
}

TEST_CASE("message send validates frame length before adding the header")
{
    unsigned char                                    storage[32]{};
    microsal::active_traits::message_buffer_handle_t message{};
    REQUIRE(osal_message_buffer_create(&message, storage, 31).ok());
    CHECK(osal_message_buffer_send(&message, storage, SIZE_MAX, microsal::NO_WAIT).code() ==
          microsal::error_code::invalid_argument);
    CHECK(osal_message_buffer_send_isr(&message, storage, SIZE_MAX).code() == microsal::error_code::invalid_argument);
    CHECK(osal_message_buffer_destroy(&message).ok());
}
