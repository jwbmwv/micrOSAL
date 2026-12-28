// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <doctest/doctest.h>
#include <osal/osal.hpp>
#include <atomic>

TEST_CASE("lifecycle: repeated worker and timer reclamation")
{
    alignas(16) static std::byte stack[65536];
    for (unsigned cycle = 0; cycle < 32U; ++cycle)
    {
        std::atomic<unsigned> calls{};
        osal::work_queue      queue{stack, sizeof(stack), 4, "reuse"};
        REQUIRE(queue.valid());
        for (unsigned i = 0; i < 4U; ++i)
        {
            REQUIRE(queue.submit([](void* arg) { ++*static_cast<std::atomic<unsigned>*>(arg); }, &calls).ok());
        }
        REQUIRE(queue.shutdown().ok());
        CHECK(calls.load() == 4U);
        CHECK(queue.shutdown().ok());
        osal::timer timer{[](void*) {}, nullptr, osal::milliseconds{1000}};
        REQUIRE(timer.start().ok());
        REQUIRE(timer.close().ok());
        CHECK(timer.close().ok());
    }
}
