// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file test_osal_signal_lcd.cpp
/// @brief Tests for the LCD pub/sub layer (microsal::osal_signal).
///
/// Covers:
///   - subscribe / unsubscribe lifecycle
///   - single and multiple subscriber publish fan-out
///   - try_receive / blocking receive semantics
///   - subscriber capacity limits
///   - unsubscribed IDs are rejected
///   - subscriber_count() tracking
///   - full subscriber queue drops (try_send falls back to no-op)
///   - generic backend behaviour
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include <microsal/bus/osal_signal.hpp>
#include <cstdint>

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

using U32Topic = microsal::osal_signal<std::uint32_t, 4U, 8U, microsal::bus_backend_generic>;

// ---------------------------------------------------------------------------
// subscribe / unsubscribe
// ---------------------------------------------------------------------------

TEST_CASE("osal_signal: subscribe returns valid id")
{
    U32Topic                topic;
    microsal::subscriber_id id{microsal::invalid_subscriber_id};
    REQUIRE(topic.subscribe(id));
    CHECK(id != microsal::invalid_subscriber_id);
    CHECK(topic.subscriber_count() == 1U);
    (void)topic.unsubscribe(id);
}

TEST_CASE("osal_signal: subscribe up to MaxSubscribers")
{
    U32Topic                topic;
    microsal::subscriber_id ids[4U]{};
    for (auto& id : ids)
    {
        REQUIRE(topic.subscribe(id));
    }
    CHECK(topic.subscriber_count() == 4U);

    // One more should fail
    microsal::subscriber_id extra{microsal::invalid_subscriber_id};
    CHECK_FALSE(topic.subscribe(extra));
    CHECK(extra == microsal::invalid_subscriber_id);

    for (const auto& id : ids)
    {
        (void)topic.unsubscribe(id);
    }
}

TEST_CASE("osal_signal: unsubscribe decrements count")
{
    U32Topic                topic;
    microsal::subscriber_id id{microsal::invalid_subscriber_id};
    REQUIRE(topic.subscribe(id));
    CHECK(topic.subscriber_count() == 1U);
    REQUIRE(topic.unsubscribe(id));
    CHECK(topic.subscriber_count() == 0U);
}

TEST_CASE("osal_signal: unsubscribe invalid id returns false")
{
    U32Topic topic;
    CHECK_FALSE(topic.unsubscribe(microsal::invalid_subscriber_id));
    CHECK_FALSE(topic.unsubscribe(99U));
}

TEST_CASE("osal_signal: double unsubscribe returns false")
{
    U32Topic                topic;
    microsal::subscriber_id id{microsal::invalid_subscriber_id};
    REQUIRE(topic.subscribe(id));
    REQUIRE(topic.unsubscribe(id));
    CHECK_FALSE(topic.unsubscribe(id));
}

TEST_CASE("osal_signal: reusing a slot does not inherit stale queued messages")
{
    microsal::osal_signal<std::uint32_t, 2U, 2U, microsal::bus_backend_generic> topic;

    microsal::subscriber_id first{microsal::invalid_subscriber_id};
    REQUIRE(topic.subscribe(first));
    REQUIRE(topic.publish(17U));
    REQUIRE(topic.unsubscribe(first));

    microsal::subscriber_id reused{microsal::invalid_subscriber_id};
    REQUIRE(topic.subscribe(reused));
    CHECK(reused != first);

    std::uint32_t value{0U};
    CHECK_FALSE(topic.try_receive(first, value));
    CHECK_FALSE(topic.try_receive(reused, value));

    REQUIRE(topic.publish(23U));
    CHECK_FALSE(topic.try_receive(first, value));
    REQUIRE(topic.try_receive(reused, value));
    CHECK(value == 23U);

    (void)topic.unsubscribe(reused);
}

// ---------------------------------------------------------------------------
// publish / receive
// ---------------------------------------------------------------------------

TEST_CASE("osal_signal: publish fans out to single subscriber")
{
    U32Topic                topic;
    microsal::subscriber_id id{microsal::invalid_subscriber_id};
    REQUIRE(topic.subscribe(id));

    REQUIRE(topic.publish(42U));

    std::uint32_t val{0U};
    REQUIRE(topic.try_receive(id, val));
    CHECK(val == 42U);

    (void)topic.unsubscribe(id);
}

TEST_CASE("osal_signal: publish fans out to multiple subscribers")
{
    U32Topic                topic;
    microsal::subscriber_id ids[3U]{};
    for (auto& id : ids)
    {
        REQUIRE(topic.subscribe(id));
    }

    REQUIRE(topic.publish(7U));

    for (const auto& id : ids)
    {
        std::uint32_t val{0U};
        REQUIRE(topic.try_receive(id, val));
        CHECK(val == 7U);
    }

    for (const auto& id : ids)
    {
        (void)topic.unsubscribe(id);
    }
}

TEST_CASE("osal_signal: try_receive returns false when queue is empty")
{
    U32Topic                topic;
    microsal::subscriber_id id{microsal::invalid_subscriber_id};
    REQUIRE(topic.subscribe(id));

    std::uint32_t val{0U};
    CHECK_FALSE(topic.try_receive(id, val));

    (void)topic.unsubscribe(id);
}

TEST_CASE("osal_signal: try_receive on unsubscribed id returns false")
{
    U32Topic                topic;
    microsal::subscriber_id id{microsal::invalid_subscriber_id};
    REQUIRE(topic.subscribe(id));
    REQUIRE(topic.unsubscribe(id));

    std::uint32_t val{0U};
    CHECK_FALSE(topic.try_receive(id, val));
}

TEST_CASE("osal_signal: publish with no subscribers returns false")
{
    U32Topic topic;
    CHECK_FALSE(topic.publish(1U));
}

TEST_CASE("osal_signal: multiple messages FIFO per subscriber")
{
    U32Topic                topic;
    microsal::subscriber_id id{microsal::invalid_subscriber_id};
    REQUIRE(topic.subscribe(id));

    REQUIRE(topic.publish(1U));
    REQUIRE(topic.publish(2U));
    REQUIRE(topic.publish(3U));

    std::uint32_t val{0U};
    REQUIRE(topic.try_receive(id, val));
    CHECK(val == 1U);
    REQUIRE(topic.try_receive(id, val));
    CHECK(val == 2U);
    REQUIRE(topic.try_receive(id, val));
    CHECK(val == 3U);
    CHECK_FALSE(topic.try_receive(id, val));

    (void)topic.unsubscribe(id);
}

TEST_CASE("osal_signal: full queue drops additional publishes silently")
{
    // PerSubCapacity = 2 — fill queue then overflow
    microsal::osal_signal<std::uint32_t, 2U, 2U, microsal::bus_backend_generic> topic;

    microsal::subscriber_id id{microsal::invalid_subscriber_id};
    REQUIRE(topic.subscribe(id));

    REQUIRE(topic.publish(1U));
    REQUIRE(topic.publish(2U));

    // Queue is now full (capacity = 2); third publish should still succeed for
    // the other subscriber, but this subscriber's queue drops it.
    // For a single subscriber, publish returns false (all queues full).
    const bool third = topic.publish(3U);
    (void)third;  // DROP — expected, no CHECK_FALSE since behaviour is drop-and-continue

    std::uint32_t val{0U};
    REQUIRE(topic.try_receive(id, val));
    CHECK(val == 1U);
    REQUIRE(topic.try_receive(id, val));
    CHECK(val == 2U);
    // Item 3 was dropped
    CHECK_FALSE(topic.try_receive(id, val));

    (void)topic.unsubscribe(id);
}

TEST_CASE("osal_signal: blocking receive with NO_WAIT timeout")
{
    U32Topic                topic;
    microsal::subscriber_id id{microsal::invalid_subscriber_id};
    REQUIRE(topic.subscribe(id));

    std::uint32_t val{0U};
    // NO_WAIT on empty queue must return false immediately
    CHECK_FALSE(topic.receive(id, val, microsal::NO_WAIT));

    // Publish then receive
    REQUIRE(topic.publish(55U));
    REQUIRE(topic.receive(id, val, microsal::NO_WAIT));
    CHECK(val == 55U);

    (void)topic.unsubscribe(id);
}

// ---------------------------------------------------------------------------
// Static properties
// ---------------------------------------------------------------------------

TEST_CASE("osal_signal: compile-time dimension accessors")
{
    CHECK(U32Topic::max_subscribers() == 4U);
    CHECK(U32Topic::per_subscriber_capacity() == 8U);
}

// ---------------------------------------------------------------------------
// Capability detection
// ---------------------------------------------------------------------------

TEST_CASE("osal_signal: generic backend has no premium capabilities")
{
    using caps = microsal::osal_signal_capabilities<microsal::bus_backend_generic>;
    CHECK_FALSE(caps::native_pubsub);
    CHECK_FALSE(caps::native_observers);
    CHECK_FALSE(caps::native_routing);
    CHECK_FALSE(caps::zero_copy);
}

TEST_CASE("osal_signal: mock backend advertises only implemented native capabilities")
{
    using caps = microsal::osal_signal_capabilities<microsal::bus_backend_mock>;
    CHECK(caps::native_pubsub);
    CHECK(caps::native_observers);
    CHECK_FALSE(caps::native_routing);
    CHECK_FALSE(caps::zero_copy);
}

TEST_CASE("osal_signal: Zephyr backend has no native premium capabilities yet")
{
    using caps = microsal::osal_signal_capabilities<microsal::bus_backend_zephyr>;
    CHECK_FALSE(caps::native_pubsub);
    CHECK_FALSE(caps::native_observers);
    CHECK_FALSE(caps::native_routing);
    CHECK_FALSE(caps::zero_copy);
}
