// SPDX-License-Identifier: Apache-2.0
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include <osal/notification.hpp>
#include <osal/semaphore.hpp>

#include <atomic>
#include <cstring>
#include <cstdlib>

namespace
{
std::atomic<bool>             capture_failure{false};
std::atomic<unsigned>         failure_count{0U};
std::atomic<osal::error_code> failure_code{osal::error_code::ok};
std::atomic<const char*>      failure_operation{nullptr};
#if defined(OSAL_TEST_CONDVAR_WAIT_FAULTS)
unsigned wait_failures_remaining{0U};
unsigned wait_call_count{0U};
osal::result (*wait_completion)(void*) noexcept = nullptr;
void* wait_context                              = nullptr;
#endif
}  // namespace

#if defined(OSAL_TEST_CONDVAR_WAIT_FAULTS)
OSAL_DETAIL_C_LINKAGE_WARNING_DISABLE
extern "C" osal::result osal_test_real_condvar_wait(osal::active_traits::condvar_handle_t*,
                                                    osal::active_traits::mutex_handle_t*, osal::tick_t) noexcept
    asm("__real_osal_condvar_wait");
extern "C" osal::result osal_test_wrap_condvar_wait(osal::active_traits::condvar_handle_t*,
                                                    osal::active_traits::mutex_handle_t*, osal::tick_t) noexcept
    asm("__wrap_osal_condvar_wait");
extern "C" osal::result osal_test_wrap_condvar_wait(osal::active_traits::condvar_handle_t* handle,
                                                    osal::active_traits::mutex_handle_t*   mutex,
                                                    osal::tick_t                           timeout) noexcept
{
    if (wait_completion == nullptr)
    {
        return osal_test_real_condvar_wait(handle, mutex, timeout);
    }
    ++wait_call_count;
    if (wait_failures_remaining != 0U)
    {
        --wait_failures_remaining;
        return osal::error_code::out_of_resources;
    }

    const auto unlocked = osal_mutex_unlock(mutex);
    if (!unlocked.ok())
    {
        return unlocked;
    }
    const auto completed = wait_completion(wait_context);
    const auto locked    = osal_mutex_lock(mutex, osal::WAIT_FOREVER);
    return locked.ok() ? completed : locked;
}
OSAL_DETAIL_C_LINKAGE_WARNING_RESTORE
#endif

namespace osal::detail
{

extern "C" void osal_on_unchecked_failure(const char* operation, error_code code) noexcept
{
    if (capture_failure.load(std::memory_order_relaxed))
    {
        failure_operation.store(operation, std::memory_order_relaxed);
        failure_code.store(code, std::memory_order_relaxed);
        failure_count.fetch_add(1U, std::memory_order_relaxed);
        return;
    }
#ifndef NDEBUG
    std::abort();
#endif
}

}  // namespace osal::detail

TEST_CASE("unchecked semaphore failures are reported through the hook")
{
    osal::semaphore invalid{osal::semaphore_type::counting, 0U, 0U};
    REQUIRE_FALSE(invalid.valid());

    failure_count.store(0U, std::memory_order_relaxed);
    failure_code.store(osal::error_code::ok, std::memory_order_relaxed);
    failure_operation.store(nullptr, std::memory_order_relaxed);
    capture_failure.store(true, std::memory_order_relaxed);
    invalid.take();
    capture_failure.store(false, std::memory_order_relaxed);

    CHECK(failure_count.load(std::memory_order_relaxed) == 1U);
    CHECK(failure_code.load(std::memory_order_relaxed) == osal::error_code::not_initialized);
    const char* operation = failure_operation.load(std::memory_order_relaxed);
    REQUIRE(operation != nullptr);
    CHECK(std::strcmp(operation, "osal::semaphore::take") == 0);
}

#if defined(OSAL_TEST_CONDVAR_WAIT_FAULTS)
TEST_CASE("predicate waits distinguish unchecked retry from checked errors")
{
    osal::mutex   mutex;
    osal::condvar cv;
    REQUIRE(mutex.valid());
    REQUIRE(cv.valid());
    osal::mutex::checked_lock_guard lock{mutex};
    REQUIRE(lock.status().ok());

    bool ready              = false;
    wait_call_count         = 0U;
    wait_failures_remaining = 2U;
    wait_context            = &ready;
    wait_completion         = [](void* context) noexcept -> osal::result
    {
        *static_cast<bool*>(context) = true;
        return osal::ok();
    };
    failure_count.store(0U, std::memory_order_relaxed);
    capture_failure.store(true, std::memory_order_relaxed);

    SUBCASE("unchecked wait reports each failure and waits for the predicate")
    {
        cv.wait(mutex, [&ready]() noexcept { return ready; });
        CHECK(ready);
        CHECK(wait_call_count == 3U);
        CHECK(failure_count.load(std::memory_order_relaxed) == 2U);
        CHECK(failure_code.load(std::memory_order_relaxed) == osal::error_code::out_of_resources);
    }

    SUBCASE("checked wait returns the first error without reporting it")
    {
        const auto status = cv.checked_wait(mutex, [&ready]() noexcept { return ready; });
        CHECK(status == osal::error_code::out_of_resources);
        CHECK_FALSE(ready);
        CHECK(wait_call_count == 1U);
        CHECK(failure_count.load(std::memory_order_relaxed) == 0U);
    }

    capture_failure.store(false, std::memory_order_relaxed);
    wait_completion = nullptr;
    wait_context    = nullptr;
}

TEST_CASE("notification waits do not consume a slot after a backend wait failure")
{
    osal::notification<1> note;
    REQUIRE(note.valid());

    wait_call_count         = 0U;
    wait_failures_remaining = 2U;
    wait_context            = &note;
    wait_completion         = [](void* context) noexcept -> osal::result
    { return static_cast<osal::notification<1>*>(context)->notify(0x12345678U); };
    failure_count.store(0U, std::memory_order_relaxed);
    capture_failure.store(true, std::memory_order_relaxed);

    std::uint32_t value  = 0xFFFFFFFFU;
    const auto    status = note.wait(0U, osal::milliseconds{-1}, &value);

    capture_failure.store(false, std::memory_order_relaxed);
    wait_completion = nullptr;
    wait_context    = nullptr;

    CHECK(status.ok());
    CHECK(value == 0x12345678U);
    CHECK(wait_call_count == 3U);
    CHECK(failure_count.load(std::memory_order_relaxed) == 2U);
    CHECK(failure_code.load(std::memory_order_relaxed) == osal::error_code::out_of_resources);
    CHECK_FALSE(note.pending());
}
#endif
