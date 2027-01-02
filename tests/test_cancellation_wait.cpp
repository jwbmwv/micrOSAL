// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include <microsal/object_wait_set.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <new>
#include <thread>

using namespace std::chrono_literals;

#ifdef OSAL_TEST_WAIT_SIGNAL_FAULTS
namespace
{
std::atomic<bool>     fail_create{false};
std::atomic<bool>     fail_take{false};
std::atomic<bool>     fail_give{false};
std::atomic<unsigned> forever_takes{0U};
}  // namespace
#ifdef OSAL_TEST_WAIT_SIGNAL_DESTROY_FAULTS
namespace
{
std::atomic<bool> fail_destroy{false};
}
#endif
// GNU ld --wrap requires these symbol names.
// NOLINTBEGIN(bugprone-reserved-identifier)
extern "C"
{
#ifdef OSAL_TEST_WAIT_SIGNAL_DESTROY_FAULTS
    microsal::result __real_osal_semaphore_destroy(microsal::active_traits::semaphore_handle_t*) noexcept;
    microsal::result __wrap_osal_semaphore_destroy(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        const auto status = __real_osal_semaphore_destroy(handle);
        return status.ok() && fail_destroy.load() ? microsal::result{microsal::error_code::unknown} : status;
    }
#endif
    microsal::result __real_osal_semaphore_create(microsal::active_traits::semaphore_handle_t*, unsigned,
                                                  unsigned) noexcept;
    microsal::result __real_osal_semaphore_take(microsal::active_traits::semaphore_handle_t*,
                                                microsal::tick_t) noexcept;
    microsal::result __real_osal_semaphore_give(microsal::active_traits::semaphore_handle_t*) noexcept;
    microsal::result __wrap_osal_semaphore_create(microsal::active_traits::semaphore_handle_t* handle, unsigned initial,
                                                  unsigned maximum) noexcept
    {
        return fail_create.load() ? microsal::result{microsal::error_code::out_of_resources}
                                  : __real_osal_semaphore_create(handle, initial, maximum);
    }
    microsal::result __wrap_osal_semaphore_take(microsal::active_traits::semaphore_handle_t* handle,
                                                microsal::tick_t                             ticks) noexcept
    {
        if (ticks == microsal::WAIT_FOREVER)
        {
            forever_takes.fetch_add(1U);
        }
        return fail_take.load() ? microsal::result{microsal::error_code::unknown}
                                : __real_osal_semaphore_take(handle, ticks);
    }
    microsal::result __wrap_osal_semaphore_give(microsal::active_traits::semaphore_handle_t* handle) noexcept
    {
        return fail_give.load() ? microsal::result{microsal::error_code::unknown} : __real_osal_semaphore_give(handle);
    }
}
// NOLINTEND(bugprone-reserved-identifier)
#endif

#ifdef OSAL_TEST_STOP_SOURCE_FAULTS
#include <csignal>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

namespace
{
std::atomic<bool> fail_source_mutex_create{false};
std::atomic<bool> fail_source_condvar_create{false};
std::atomic<bool> fail_source_lock{false};
std::atomic<bool> fail_source_notify{false};
}  // namespace
// GNU ld --wrap requires these symbol names.
// NOLINTBEGIN(bugprone-reserved-identifier)
extern "C"
{
    microsal::result __real_osal_mutex_create_config(microsal::active_traits::mutex_handle_t*,
                                                     const microsal::mutex_config*) noexcept;
    microsal::result __real_osal_condvar_create(microsal::active_traits::condvar_handle_t*) noexcept;
    microsal::result __real_osal_mutex_lock(microsal::active_traits::mutex_handle_t*, microsal::tick_t) noexcept;
    microsal::result __real_osal_condvar_notify_all(microsal::active_traits::condvar_handle_t*) noexcept;
    microsal::result __wrap_osal_mutex_create_config(microsal::active_traits::mutex_handle_t* handle,
                                                     const microsal::mutex_config*            config) noexcept
    {
        return fail_source_mutex_create.load() ? microsal::result{microsal::error_code::out_of_resources}
                                               : __real_osal_mutex_create_config(handle, config);
    }
    microsal::result __wrap_osal_condvar_create(microsal::active_traits::condvar_handle_t* handle) noexcept
    {
        return fail_source_condvar_create.load() ? microsal::result{microsal::error_code::unknown}
                                                 : __real_osal_condvar_create(handle);
    }
    microsal::result __wrap_osal_mutex_lock(microsal::active_traits::mutex_handle_t* handle,
                                            microsal::tick_t                         ticks) noexcept
    {
        return fail_source_lock.load() ? microsal::result{microsal::error_code::permission_denied}
                                       : __real_osal_mutex_lock(handle, ticks);
    }
    microsal::result __wrap_osal_condvar_notify_all(microsal::active_traits::condvar_handle_t* handle) noexcept
    {
        return fail_source_notify.load() ? microsal::result{microsal::error_code::unknown}
                                         : __real_osal_condvar_notify_all(handle);
    }
}
// NOLINTEND(bugprone-reserved-identifier)
#endif

TEST_CASE("stop: borrowed tokens and synchronous bounded callbacks")
{
    microsal::stop_source source;
    REQUIRE(source.initialization_status().ok());
    REQUIRE(source.valid());
    const auto token = source.get_token();
    CHECK(token.stop_possible());
    CHECK_FALSE(token.stop_requested());
    CHECK_FALSE(microsal::stop_token{}.stop_possible());
    CHECK(token.status().ok());
    CHECK(microsal::stop_token{}.status().ok());
    std::atomic<unsigned> calls{0U};
    auto                  increment = [](void* p) noexcept { static_cast<std::atomic<unsigned>*>(p)->fetch_add(1U); };
    {
        microsal::stop_callback removed{token, increment, &calls};
        REQUIRE(removed.status().ok());
    }
    microsal::stop_callback callback{token, increment, &calls};
    REQUIRE(callback.status().ok());
    CHECK(source.request_stop());
    CHECK_FALSE(source.request_stop());
    CHECK(token.stop_requested());
    CHECK(calls.load() == 1U);
    microsal::stop_callback late{token, increment, &calls};
    CHECK(late.status().ok());
    CHECK(calls.load() == 2U);
    microsal::stop_callback invalid{token, nullptr, nullptr};
    CHECK(invalid.status() == microsal::error_code::invalid_argument);
}

TEST_CASE("stop: checked request separates first and repeated requests")
{
    microsal::stop_source source;
    REQUIRE(source.valid());
    bool first = false;
    CHECK(source.request_stop(first).ok());
    CHECK(first);
    first = true;
    CHECK(source.request_stop(first).ok());
    CHECK_FALSE(first);
    CHECK(source.status().ok());
}

TEST_CASE("stop: callback capacity fails explicitly")
{
    microsal::stop_source source;
    struct callback_storage
    {
        alignas(microsal::stop_callback) std::byte bytes[sizeof(microsal::stop_callback)];
    };
    std::array<callback_storage, OSAL_STOP_SOURCE_MAX_CALLBACKS>         storage{};
    std::array<microsal::stop_callback*, OSAL_STOP_SOURCE_MAX_CALLBACKS> callbacks{};
    for (std::size_t i = 0U; i < callbacks.size(); ++i)
    {
        callbacks[i] =
            new (storage[i].bytes) microsal::stop_callback{source.get_token(), [](void*) noexcept {}, nullptr};
        CHECK(callbacks[i]->status().ok());
    }
    microsal::stop_callback excess{source.get_token(), [](void*) noexcept {}, nullptr};
    CHECK(excess.status() == microsal::error_code::overflow);
    if constexpr (microsal::wait_signal::is_supported)
    {
        microsal::wait_signal signal;
        REQUIRE(signal.valid());
        bool probed = false;
        CHECK(microsal::wait_until_ready(
                  signal,
                  [&]() noexcept
                  {
                      probed = true;
                      return true;
                  },
                  microsal::milliseconds{0}, source.get_token()) == microsal::error_code::overflow);
        CHECK_FALSE(probed);
    }
    for (auto* callback : callbacks)
    {
        callback->~stop_callback();
    }
}

TEST_CASE("stop: unregister and request races protect callback lifetime")
{
    for (unsigned repeat = 0U; repeat < 100U; ++repeat)
    {
        microsal::stop_source source;
        std::atomic<bool>     go{false};
        std::atomic<unsigned> calls{0U};
        std::thread           requester{[&]
                              {
                                  while (!go.load())
                                  {
                                      std::this_thread::yield();
                                  }
                                  (void)source.request_stop();
                              }};
        {
            microsal::stop_callback callback{source.get_token(), [](void* p) noexcept
                                             { static_cast<std::atomic<unsigned>*>(p)->fetch_add(1U); }, &calls};
            go.store(true);
        }
        const unsigned after_destruction = calls.load();
        requester.join();
        CHECK(calls.load() == after_destruction);
        CHECK(calls.load() <= 1U);
    }
}

TEST_CASE("stop: unregister waits for in-flight callback without holding source lock")
{
    microsal::stop_source source;
    struct context
    {
        std::atomic<bool> entered{false};
        std::atomic<bool> resume{false};
    } ctx;
    alignas(microsal::stop_callback) std::array<std::byte, sizeof(microsal::stop_callback)> storage{};
    auto*       callback = new (storage.data()) microsal::stop_callback{source.get_token(),
                                                                  [](void* p) noexcept
                                                                  {
                                                                      auto& state = *static_cast<context*>(p);
                                                                      state.entered.store(true);
                                                                      // Model a paused callback executor to test
                                                                      // unregister synchronization.
                                                                      while (!state.resume.load())
                                                                      {
                                                                          std::this_thread::yield();
                                                                      }
                                                                  },
                                                                  &ctx};
    std::thread requester{[&] { (void)source.request_stop(); }};
    while (!ctx.entered.load())
    {
        std::this_thread::yield();
    }
    std::atomic<bool> destroyed{false};
    CHECK(callback->close(microsal::milliseconds{0}) == microsal::error_code::timeout);
    CHECK(source.status().ok());
    std::thread unregister{[&]
                           {
                               callback->~stop_callback();
                               destroyed.store(true);
                           }};
    std::this_thread::sleep_for(10ms);
    CHECK_FALSE(destroyed.load());
    // This obtains the source lock while unregister awaits callback completion.
    CHECK_FALSE(source.request_stop());
    ctx.resume.store(true);
    requester.join();
    unregister.join();
    CHECK(destroyed.load());
}

TEST_CASE("stop: checked unregister is idempotent")
{
    microsal::stop_source source;
    REQUIRE(source.valid());
    unsigned                calls = 0U;
    microsal::stop_callback callback{source.get_token(), [](void* p) noexcept { ++*static_cast<unsigned*>(p); },
                                     &calls};
    REQUIRE(callback.status().ok());
    CHECK(callback.close(microsal::milliseconds{0}).ok());
    CHECK(callback.close().ok());
    CHECK(source.request_stop());
    CHECK(calls == 0U);
}

TEST_CASE("stop: distinct callback close waiters cannot steal completion wakes")
{
    for (unsigned repeat = 0U; repeat < 10U; ++repeat)
    {
        microsal::stop_source source;
        REQUIRE(source.valid());
        struct context
        {
            std::atomic<bool> entered{false};
            std::atomic<bool> resume{false};
        } first, second;
        auto invoke = [](void* p) noexcept
        {
            auto& state = *static_cast<context*>(p);
            state.entered.store(true);
            while (!state.resume.load())
            {
                std::this_thread::yield();
            }
        };
        microsal::stop_callback first_callback{source.get_token(), invoke, &first};
        microsal::stop_callback second_callback{source.get_token(), invoke, &second};
        REQUIRE(first_callback.status().ok());
        REQUIRE(second_callback.status().ok());
        microsal::result first_closed{microsal::error_code::unknown};
        microsal::result second_closed{microsal::error_code::unknown};
        std::thread      requester{[&] { (void)source.request_stop(); }};
        while (!second.entered.load())
        {
            std::this_thread::yield();
        }
        constexpr microsal::milliseconds timeout{
            std::is_same_v<microsal::active_backend, microsal::backend_baremetal> ? -1 : 2000};
        std::thread second_closer{[&] { second_closed = second_callback.close(timeout); }};
        std::this_thread::sleep_for(1ms);
        second.resume.store(true);
        while (!first.entered.load())
        {
            std::this_thread::yield();
        }
        std::thread first_closer{[&] { first_closed = first_callback.close(timeout); }};
        std::this_thread::sleep_for(1ms);
        first.resume.store(true);
        requester.join();
        first_closer.join();
        second_closer.join();
        CHECK(first_closed.ok());
        CHECK(second_closed.ok());
        CHECK(source.status().ok());
    }
}

#ifdef OSAL_TEST_STOP_SOURCE_FAULTS
TEST_CASE("stop: initialization and synchronization failures are explicit")
{
    fail_source_mutex_create.store(true);
    {
        microsal::stop_source source;
        CHECK(source.initialization_status() == microsal::error_code::out_of_resources);
        CHECK_FALSE(source.valid());
        CHECK(source.get_token().status() == microsal::error_code::out_of_resources);
        bool first = true;
        CHECK(source.request_stop(first) == microsal::error_code::out_of_resources);
        CHECK_FALSE(first);
        microsal::stop_callback callback{source.get_token(), [](void*) noexcept {}, nullptr};
        CHECK(callback.status() == microsal::error_code::out_of_resources);
        if constexpr (microsal::wait_signal::is_supported)
        {
            microsal::wait_signal signal;
            REQUIRE(signal.valid());
            bool probed = false;
            CHECK(microsal::wait_until_ready(
                      signal,
                      [&]() noexcept
                      {
                          probed = true;
                          return true;
                      },
                      microsal::milliseconds{0}, source.get_token()) == microsal::error_code::out_of_resources);
            CHECK_FALSE(probed);
        }
    }
    fail_source_mutex_create.store(false);
    fail_source_condvar_create.store(true);
    {
        microsal::stop_source source;
        CHECK(source.initialization_status() == microsal::error_code::unknown);
        CHECK(source.status() == microsal::error_code::unknown);
        microsal::stop_callback callback{source.get_token(), [](void*) noexcept {}, nullptr};
        CHECK(callback.status() == microsal::error_code::unknown);
    }
    fail_source_condvar_create.store(false);
    {
        microsal::stop_source source;
        REQUIRE(source.valid());
        fail_source_lock.store(true);
        microsal::stop_callback callback{source.get_token(), [](void*) noexcept {}, nullptr};
        CHECK(callback.status() == microsal::error_code::permission_denied);
        fail_source_lock.store(false);
        CHECK(source.status() == microsal::error_code::permission_denied);
        bool first = true;
        CHECK(source.request_stop(first) == microsal::error_code::permission_denied);
        CHECK_FALSE(first);
    }
    {
        microsal::stop_source source;
        REQUIRE(source.valid());
        microsal::stop_callback callback{source.get_token(), [](void*) noexcept {}, nullptr};
        REQUIRE(callback.status().ok());
        fail_source_lock.store(true);
        CHECK(callback.close() == microsal::error_code::permission_denied);
        fail_source_lock.store(false);
        CHECK(callback.close().ok());
    }
    {
        microsal::stop_source source;
        REQUIRE(source.valid());
        microsal::stop_callback callback{source.get_token(), [](void*) noexcept {}, nullptr};
        REQUIRE(callback.status().ok());
        fail_source_notify.store(true);
        bool first = false;
        CHECK(source.request_stop(first) == microsal::error_code::unknown);
        CHECK(first);
        CHECK(source.stop_requested());
        CHECK(source.status() == microsal::error_code::unknown);
        fail_source_notify.store(false);
        CHECK(callback.close().ok());
    }
}

TEST_CASE("stop: failed source-lock reacquisition completes unregister handoff")
{
    microsal::stop_source source;
    REQUIRE(source.valid());
    struct context
    {
        std::atomic<bool> entered{false};
        std::atomic<bool> resume{false};
    } ctx;
    alignas(microsal::stop_callback) std::array<std::byte, sizeof(microsal::stop_callback)> storage{};
    auto* callback = new (storage.data()) microsal::stop_callback{source.get_token(),
                                                                  [](void* p) noexcept
                                                                  {
                                                                      auto& state = *static_cast<context*>(p);
                                                                      state.entered.store(true);
                                                                      while (!state.resume.load())
                                                                      {
                                                                          std::this_thread::yield();
                                                                      }
                                                                      fail_source_lock.store(true);
                                                                  },
                                                                  &ctx};
    REQUIRE(callback->status().ok());
    std::thread requester{[&] { (void)source.request_stop(); }};
    while (!ctx.entered.load())
    {
        std::this_thread::yield();
    }
    microsal::result close_result{microsal::error_code::unknown};
    std::thread      unregister{[&] { close_result = callback->close(); }};
    std::this_thread::sleep_for(10ms);
    ctx.resume.store(true);
    requester.join();
    fail_source_lock.store(false);
    unregister.join();
    CHECK(close_result.ok());
    CHECK(source.status() == microsal::error_code::permission_denied);
    callback->~stop_callback();
}

TEST_CASE("stop: destructor aborts on persistent unregister failure instead of retrying forever")
{
    const auto child = fork();
    REQUIRE(child >= 0);
    if (child == 0)
    {
        const rlimit no_core{0, 0};
        if (setrlimit(RLIMIT_CORE, &no_core) != 0)
        {
            _exit(2);
        }
        alarm(3U);
        microsal::stop_source source;
        if (!source.valid())
        {
            _exit(2);
        }
        {
            microsal::stop_callback callback{source.get_token(), [](void*) noexcept {}, nullptr};
            if (!callback.status().ok())
            {
                _exit(2);
            }
            fail_source_lock.store(true);
        }
        _exit(1);
    }
    int status = 0;
    REQUIRE(waitpid(child, &status, 0) == child);
    REQUIRE(WIFSIGNALED(status));
    CHECK(WTERMSIG(status) == SIGABRT);
}

TEST_CASE("stop: late synchronous callbacks do not require unregistering")
{
    microsal::stop_source source;
    REQUIRE(source.valid());
    REQUIRE(source.request_stop());
    {
        microsal::stop_callback callback{source.get_token(), [](void*) noexcept {}, nullptr};
        REQUIRE(callback.status().ok());
        fail_source_lock.store(true);
        CHECK(callback.close().ok());
    }
    fail_source_lock.store(false);
    CHECK(source.status().ok());
}
#endif

TEST_CASE("stop: registration racing request invokes callback exactly once")
{
    for (unsigned repeat = 0U; repeat < 100U; ++repeat)
    {
        microsal::stop_source   source;
        std::atomic<unsigned>   calls{0U};
        std::thread             requester{[&] { (void)source.request_stop(); }};
        microsal::stop_callback callback{source.get_token(), [](void* p) noexcept
                                         { static_cast<std::atomic<unsigned>*>(p)->fetch_add(1U); }, &calls};
        requester.join();
        CHECK(calls.load() == 1U);
    }
}

TEST_CASE("stop: callback may register another callback without source lock deadlock")
{
    microsal::stop_source source;
    struct context
    {
        microsal::stop_source& source;
        unsigned               calls = 0U;
    } ctx{source};
    microsal::stop_callback callback{source.get_token(),
                                     [](void* p) noexcept
                                     {
                                         auto&                   state = *static_cast<context*>(p);
                                         microsal::stop_callback nested{state.source.get_token(), [](void* arg) noexcept
                                                                        { ++static_cast<context*>(arg)->calls; }, p};
                                     },
                                     &ctx};
    CHECK(source.request_stop());
    CHECK(ctx.calls == 1U);
}

TEST_CASE("wait signal: unsupported backends report explicit capability failure")
{
    if constexpr (!microsal::wait_signal::is_supported)
    {
        const auto            before = microsal::diagnostics(microsal::diagnostic_resource::semaphore).snapshot();
        microsal::wait_signal signal;
        CHECK_FALSE(signal.valid());
        CHECK(signal.status() == microsal::error_code::not_supported);
        CHECK(signal.notify() == microsal::error_code::not_supported);
        CHECK(signal.notify_from_isr() == microsal::error_code::not_supported);
        bool probed = false;
        CHECK(microsal::wait_until_ready(signal,
                                         [&]() noexcept
                                         {
                                             probed = true;
                                             return true;
                                         }) == microsal::error_code::not_supported);
        CHECK_FALSE(probed);
        microsal::object_wait_set objects;
        std::size_t               count = 1U;
        CHECK(objects.wait(signal, nullptr, 0U, count) == microsal::error_code::not_supported);
        CHECK(count == 0U);
        const auto after = microsal::diagnostics(microsal::diagnostic_resource::semaphore).snapshot();
        if constexpr (microsal::diagnostics_enabled)
        {
            CHECK(after.in_use == before.in_use);
            CHECK(after.attempts == before.attempts);
        }
    }
    else
    {
        microsal::wait_signal::require_support();
        microsal::wait_signal signal;
        CHECK(signal.valid());
    }
}

TEST_SUITE("native event-driven waits" * doctest::skip(!microsal::wait_signal::is_supported))
{
    TEST_CASE("event wait: producer mutation wakes multiple-object readiness")
    {
        microsal::wait_signal     signal;
        microsal::queue<int, 2>   first;
        microsal::queue<int, 2>   second;
        microsal::object_wait_set objects;
        REQUIRE(signal.valid());
        REQUIRE(first.valid());
        REQUIRE(second.valid());
        REQUIRE(objects.add(first, 10).ok());
        REQUIRE(objects.add(second, 20).ok());
        std::atomic<bool> waiting{false};
        microsal::result  status{microsal::error_code::unknown};
        int               id      = 0;
        std::size_t       n_ready = 0U;
        std::thread       consumer{[&]
                             {
                                 waiting.store(true);
                                 status = objects.wait(signal, &id, 1U, n_ready, microsal::milliseconds{2000});
                             }};
        while (!waiting.load())
        {
            std::this_thread::yield();
        }
        std::this_thread::sleep_for(10ms);
        CHECK(second.send(42).ok());
        CHECK(signal.notify().ok());
        consumer.join();
        CHECK(status.ok());
        CHECK(n_ready == 1U);
        CHECK(id == 20);
        CHECK_FALSE(second.empty());
        CHECK(first.send(7).ok());
        CHECK(signal.notify().ok());
        std::array<int, 1> truncated{};
        CHECK(objects.wait(signal, std::span<int>{truncated}, n_ready, microsal::milliseconds{0}).ok());
        CHECK(n_ready == 1U);
        CHECK(truncated[0] == 10);
        CHECK(objects.wait(signal, nullptr, 0U, n_ready, microsal::milliseconds{0}).ok());
        CHECK(n_ready == 0U);
        CHECK(objects.wait(truncated.data(), truncated.size(), n_ready, microsal::milliseconds{0}).ok());
        CHECK(n_ready == 1U);
    }

    TEST_CASE("event wait: notification in probe-to-block window cannot be lost")
    {
        microsal::wait_signal signal;
        REQUIRE(signal.valid());
        bool       ready  = false;
        unsigned   probes = 0U;
        const auto r      = microsal::wait_until_ready(
            signal,
            [&]() noexcept
            {
                ++probes;
                if (!ready)
                {
                    ready = true;
                    (void)signal.notify();
                    return false;
                }
                return true;
            },
            microsal::milliseconds{100});
        CHECK(r.ok());
        CHECK(probes == 2U);
    }

    TEST_CASE("event wait: cancellation wakes indefinite native semaphore wait")
    {
        microsal::wait_signal     signal;
        microsal::stop_source     source;
        microsal::object_wait_set objects;
        REQUIRE(signal.valid());
        std::atomic<bool> entered{false};
        microsal::result  status{microsal::error_code::unknown};
#ifdef OSAL_TEST_WAIT_SIGNAL_FAULTS
        forever_takes.store(0U);
#endif
        std::thread consumer{[&]
                             {
                                 entered.store(true);
                                 std::size_t count = 0U;
                                 status = objects.wait(signal, nullptr, 0U, count, microsal::milliseconds{-1},
                                                       source.get_token());
                             }};
        while (!entered.load())
        {
            std::this_thread::yield();
        }
        std::this_thread::sleep_for(20ms);
#ifdef OSAL_TEST_WAIT_SIGNAL_FAULTS
        CHECK(forever_takes.load() == 1U);
#endif
        const auto started = std::chrono::steady_clock::now();
        CHECK(source.request_stop());
        consumer.join();
        CHECK(status.code() == microsal::error_code::cancelled);
        CHECK(std::chrono::steady_clock::now() - started < 500ms);
        CHECK(microsal::wait_until_ready(
                  signal, []() noexcept { return true; }, microsal::milliseconds{-1}, source.get_token()) ==
              microsal::error_code::cancelled);
    }

    TEST_CASE("event wait: cancellation is registered before the first probe")
    {
        microsal::wait_signal signal;
        microsal::stop_source source;
        REQUIRE(signal.valid());
        unsigned   probes = 0U;
        const auto r      = microsal::wait_until_ready(
            signal,
            [&]() noexcept
            {
                ++probes;
                (void)source.request_stop();
                return false;
            },
            microsal::milliseconds{-1}, source.get_token());
        CHECK(r == microsal::error_code::cancelled);
        CHECK(probes == 1U);
    }

    TEST_CASE("event wait: finite monotonic deadline survives repeated unrelated wakes")
    {
        microsal::wait_signal signal;
        REQUIRE(signal.valid());
        std::atomic<bool> done{false};
        std::thread       producer{[&]
                             {
                                 while (!done.load())
                                 {
                                     (void)signal.notify();
                                     std::this_thread::sleep_for(1ms);
                                 }
                             }};
        const auto        started = std::chrono::steady_clock::now();
        const auto r = microsal::wait_until_ready(signal, []() noexcept { return false; }, microsal::milliseconds{40});
        const auto elapsed = std::chrono::steady_clock::now() - started;
        done.store(true);
        producer.join();
        CHECK(r == microsal::error_code::timeout);
        CHECK(elapsed >= 35ms);
        CHECK(elapsed < 500ms);
        CHECK(microsal::wait_until_ready(
                  signal, []() noexcept { return false; }, microsal::milliseconds{0}) == microsal::error_code::timeout);
    }

    TEST_CASE("event wait: exclusive ownership and coalescing are explicit")
    {
        microsal::wait_signal signal;
        REQUIRE(signal.valid());
        CHECK(signal.begin_wait().ok());
        CHECK(microsal::wait_until_ready(signal, []() noexcept { return true; }) ==
              microsal::error_code::already_exists);
        signal.end_wait();
        for (unsigned i = 0U; i < 100U; ++i)
        {
            CHECK(signal.notify().ok());
        }
        CHECK(signal.generation() == 100U);
        if constexpr (!microsal::wait_signal::isr_notification_supported)
        {
            CHECK(signal.notify_from_isr() == microsal::error_code::not_supported);
        }
    }

    TEST_CASE("event wait: native semaphore lifetime gauges are counted globally")
    {
        auto&      counters = microsal::diagnostics(microsal::diagnostic_resource::semaphore);
        const auto before   = counters.snapshot();
        {
            microsal::wait_signal first;
            microsal::wait_signal second;
            REQUIRE(first.valid());
            REQUIRE(second.valid());
            const auto created = counters.snapshot();
            if constexpr (microsal::diagnostics_enabled)
            {
                CHECK(created.in_use == before.in_use + 2U);
                CHECK(created.attempts == before.attempts);
                CHECK(created.successes == before.successes);
                CHECK(created.high_water >= created.in_use);
            }
            CHECK(first.notify().ok());
            if constexpr (!microsal::wait_signal::isr_notification_supported)
            {
                CHECK(first.notify_from_isr() == microsal::error_code::not_supported);
            }
            if constexpr (microsal::diagnostics_enabled)
            {
                CHECK(counters.snapshot().attempts == created.attempts);
            }
        }
        const auto destroyed = counters.snapshot();
        if constexpr (microsal::diagnostics_enabled)
        {
            CHECK(destroyed.in_use == before.in_use);
            CHECK(destroyed.attempts == before.attempts);
            CHECK(destroyed.successes == before.successes);
        }
    }

#ifdef OSAL_TEST_WAIT_SIGNAL_FAULTS
    TEST_CASE("event wait: finite deadline bounds backend notification failure")
    {
        microsal::wait_signal signal;
        REQUIRE(signal.valid());
        std::atomic<bool> entered{false};
        microsal::result  status{microsal::error_code::ok};
        std::thread       consumer{[&]
                             {
                                 status = microsal::wait_until_ready(
                                     signal,
                                     [&]() noexcept
                                     {
                                         entered.store(true);
                                         return false;
                                     },
                                     microsal::milliseconds{80});
                             }};
        while (!entered.load())
        {
            std::this_thread::yield();
        }
        std::this_thread::sleep_for(10ms);
        fail_give.store(true);
        CHECK(signal.notify() == microsal::error_code::unknown);
        fail_give.store(false);
        consumer.join();
        CHECK(status == microsal::error_code::unknown);
        CHECK(signal.status() == microsal::error_code::unknown);
    }

#ifdef OSAL_TEST_WAIT_SIGNAL_DESTROY_FAULTS
    TEST_CASE("event wait: failed native destroy does not release diagnostics")
    {
        auto&      counters = microsal::diagnostics(microsal::diagnostic_resource::semaphore);
        const auto before   = counters.snapshot();
        {
            microsal::wait_signal signal;
            REQUIRE(signal.valid());
            fail_destroy.store(true);
        }
        fail_destroy.store(false);
        const auto failed = counters.snapshot();
        if constexpr (microsal::diagnostics_enabled)
        {
            CHECK(failed.in_use == before.in_use + 1U);
            CHECK(failed.attempts == before.attempts);
            CHECK(failed.failures == before.failures);
        }
        // The mock reported failure after native cleanup; balance the fixture gauge.
        counters.release();
    }
#endif
    TEST_CASE("event wait: semaphore failures are returned without fallback")
    {
        auto&      counters = microsal::diagnostics(microsal::diagnostic_resource::semaphore);
        const auto before   = counters.snapshot();
        fail_create.store(true);
        {
            microsal::wait_signal signal;
            CHECK_FALSE(signal.valid());
            CHECK(signal.status() == microsal::error_code::out_of_resources);
            CHECK(signal.notify() == microsal::error_code::out_of_resources);
            CHECK(microsal::wait_until_ready(signal, []() noexcept { return true; }) ==
                  microsal::error_code::out_of_resources);
        }
        fail_create.store(false);
        const auto failed = counters.snapshot();
        if constexpr (microsal::diagnostics_enabled)
        {
            CHECK(failed.in_use == before.in_use);
            CHECK(failed.attempts == before.attempts);
            CHECK(failed.failures == before.failures);
        }
        microsal::wait_signal signal;
        REQUIRE(signal.valid());
        fail_take.store(true);
        CHECK(microsal::wait_until_ready(signal, []() noexcept { return false; }) == microsal::error_code::unknown);
        fail_take.store(false);
        fail_give.store(true);
        CHECK(signal.notify() == microsal::error_code::unknown);
        fail_give.store(false);
        CHECK(signal.status() == microsal::error_code::unknown);
        CHECK(microsal::wait_until_ready(signal, []() noexcept { return true; }) == microsal::error_code::unknown);
    }
#endif
}  // TEST_SUITE
