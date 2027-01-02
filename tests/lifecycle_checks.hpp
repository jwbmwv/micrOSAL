// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

#pragma once

#ifndef MICROSAL_TESTS_LIFECYCLE_CHECKS_HPP
#define MICROSAL_TESTS_LIFECYCLE_CHECKS_HPP

#include <doctest/doctest.h>
#include <microsal/microsal.hpp>
#include <atomic>

TEST_CASE("lifecycle: repeated worker and timer reclamation")
{
    alignas(16) static std::byte stack[65536];
    for (unsigned cycle = 0; cycle < 32U; ++cycle)
    {
        std::atomic<unsigned> calls{};
        microsal::work_queue  queue{stack, sizeof(stack), 4, "reuse"};
        REQUIRE(queue.valid());
        for (unsigned i = 0; i < 4U; ++i)
        {
            REQUIRE(queue.submit([](void* arg) { ++*static_cast<std::atomic<unsigned>*>(arg); }, &calls).ok());
        }
        REQUIRE(queue.shutdown().ok());
        CHECK(calls.load() == 4U);
        CHECK(queue.shutdown().ok());
        microsal::timer timer{[](void*) {}, nullptr, microsal::milliseconds{1000}};
        REQUIRE(timer.start().ok());
        REQUIRE(timer.close().ok());
        CHECK(timer.close().ok());
    }
}

#endif  // MICROSAL_TESTS_LIFECYCLE_CHECKS_HPP
