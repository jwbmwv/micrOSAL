// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file test_notification.cpp
/// @brief Tests for microsal::notification<Slots>.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include <microsal/microsal.hpp>

#include <atomic>

TEST_CASE("notification: construction succeeds")
{
    microsal::notification<2> note;
    CHECK(note.valid());
    CHECK_FALSE(note.pending(0));
    CHECK(note.peek(0) == 0U);
}

TEST_CASE("notification: overwrite and wait round-trip")
{
    microsal::notification<2> note;
    REQUIRE(note.valid());

    static std::atomic<std::uint32_t> received{0U};
    static microsal::semaphore        ready{microsal::semaphore_type::binary, 0U};
    static microsal::semaphore        done{microsal::semaphore_type::binary, 0U};
    REQUIRE(ready.valid());
    REQUIRE(done.valid());

    auto worker = [](void* arg)
    {
        auto* n = static_cast<microsal::notification<2>*>(arg);
        ready.give();
        std::uint32_t value = 0U;
        const auto    r     = n->wait(1U, microsal::milliseconds{2000}, &value);
        if (r.ok())
        {
            received.store(value);
        }
        done.give();
    };

    alignas(16) static std::uint8_t stack[65536];
    microsal::thread                t;
    microsal::thread_config         cfg{};
    cfg.entry       = worker;
    cfg.arg         = &note;
    cfg.stack       = stack;
    cfg.stack_bytes = sizeof(stack);
    cfg.name        = "note_worker";
    REQUIRE(t.create(cfg).ok());

    CHECK(ready.take_for(microsal::milliseconds{2000}));
    CHECK(note.notify(0x12345678U, microsal::notification_action::overwrite, 1U).ok());
    CHECK(done.take_for(microsal::milliseconds{2000}));
    CHECK(received.load() == 0x12345678U);
    CHECK_FALSE(note.pending(1U));
    REQUIRE(t.join().ok());
}

TEST_CASE("notification: no_overwrite reports would_block when pending")
{
    microsal::notification<1> note;
    REQUIRE(note.valid());

    CHECK(note.notify(0xAAU, microsal::notification_action::overwrite, 0U).ok());
    CHECK(note.notify(0x55U, microsal::notification_action::no_overwrite, 0U) == microsal::error_code::would_block);
    CHECK(note.peek(0U) == 0xAAU);
}

TEST_CASE("notification: invalid actions and indices leave slot state unchanged")
{
    microsal::notification<1> notification;
    REQUIRE(notification.valid());
    constexpr auto invalid_action = static_cast<microsal::notification_action>(255U);

    CHECK(notification.notify(0x55U, invalid_action) == microsal::error_code::invalid_argument);
    CHECK_FALSE(notification.pending());
    CHECK(notification.peek() == 0U);

    REQUIRE(notification.notify(0xAAU).ok());
    CHECK(notification.notify(0x55U, invalid_action) == microsal::error_code::invalid_argument);
    CHECK(notification.notify(0x55U, microsal::notification_action::overwrite, 1U) ==
          microsal::error_code::invalid_argument);
    CHECK(notification.pending());
    CHECK(notification.peek() == 0xAAU);

    REQUIRE(notification.notify(0x33U).ok());
    CHECK(notification.peek() == 0x33U);
}

TEST_CASE("notification: set_bits and increment update the slot")
{
    microsal::notification<1> note;
    REQUIRE(note.valid());

    CHECK(note.notify(0x01U, microsal::notification_action::overwrite, 0U).ok());
    CHECK(note.notify(0x04U, microsal::notification_action::set_bits, 0U).ok());
    CHECK(note.peek(0U) == 0x05U);

    CHECK(note.notify(0U, microsal::notification_action::increment, 0U).ok());
    CHECK(note.peek(0U) == 0x06U);
}

TEST_CASE("notification: slots are isolated")
{
    microsal::notification<3> note;
    REQUIRE(note.valid());

    CHECK(note.notify(7U, microsal::notification_action::overwrite, 0U).ok());
    CHECK(note.notify(9U, microsal::notification_action::overwrite, 2U).ok());

    CHECK(note.pending(0U));
    CHECK_FALSE(note.pending(1U));
    CHECK(note.pending(2U));
    CHECK(note.peek(0U) == 7U);
    CHECK(note.peek(2U) == 9U);
}

TEST_CASE("notification: wait times out when no notification arrives")
{
    microsal::notification<1> note;
    REQUIRE(note.valid());

    std::uint32_t value = 0U;
    CHECK(note.wait(0U, microsal::milliseconds{20}, &value) == microsal::error_code::timeout);
    CHECK(value == 0U);
}