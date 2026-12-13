// SPDX-License-Identifier: Apache-2.0
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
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
}  // namespace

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
