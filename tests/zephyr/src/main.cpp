// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file main.cpp
/// @brief Zephyr ztest suite for MicrOSAL — exercises the Zephyr backend.
///
/// This application covers all major OSAL primitives using Zephyr's
/// standard ztest framework.  It can be built for any Zephyr-supported
/// board:
///
///   west build -b native_sim tests/zephyr
///   west build -b qemu_cortex_m3 tests/zephyr
///   "$ZEPHYR_BASE/scripts/twister" -T tests/zephyr
///
/// Users can retarget to real hardware by switching the board argument.
///

#include <zephyr/ztest.h>
#include <zephyr/kernel.h>
#include <microsal/bus/osal_bus.hpp>
#include <microsal/bus/osal_signal_premium.hpp>
#include <microsal/irq_mask_guard.hpp>
#include <microsal/microsal.hpp>
#include <atomic>
#include <cstring>
#include <cstdint>

// Zephyr stacks must be declared with K_THREAD_STACK_DEFINE for proper
// metadata & guard regions.  These are shared across tests (sequential execution).
K_THREAD_STACK_DEFINE(z_test_stack, 4096);
K_THREAD_STACK_DEFINE(z_wq_stack, 4096);
K_THREAD_STACK_DEFINE(z_xthread_stack, 4096);
K_THREAD_STACK_DEFINE(z_xef_stack, 4096);
K_THREAD_STACK_DEFINE(z_sb_stack, 2048);
K_THREAD_STACK_DEFINE(z_mb_stack, 2048);
K_THREAD_STACK_DEFINE(z_cv_wait_stack, 2048);
K_THREAD_STACK_DEFINE(z_tld_stack, 2048);
K_THREAD_STACK_DEFINE(z_rwlock_ra_stack, 2048);
K_THREAD_STACK_DEFINE(z_rwlock_rb_stack, 2048);
K_THREAD_STACK_DEFINE(z_note_stack, 2048);
K_THREAD_STACK_DEFINE(z_barrier_a_stack, 2048);
K_THREAD_STACK_DEFINE(z_barrier_b_stack, 2048);
K_THREAD_STACK_DEFINE(z_barrier_c_stack, 2048);
alignas(std::uint32_t) static std::uint8_t z_pool_buf[sizeof(std::uint32_t) * 16U];

// =========================================================================
// Clock
// =========================================================================

ZTEST(osal_clock, test_monotonic_positive)
{
    auto now = microsal::monotonic_clock::now();
    // Monotonic clock should return a time point > epoch on a running system.
    auto ms = std::chrono::duration_cast<microsal::milliseconds>(now.time_since_epoch());
    zassert_true(ms.count() >= 0, "monotonic clock should be >= 0");
}

ZTEST(osal_clock, test_ticks_nonzero)
{
    // On native_sim the tick counter may be zero at boot, so just check
    // that the function returns without error.
    microsal::tick_t t = microsal::clock_utils::now_ticks();
    zassert_true(t >= 0, "ticks should be >= 0 on a running kernel");
}

ZTEST(osal_clock, test_tick_conversion_uses_kernel_frequency)
{
    constexpr auto hz = CONFIG_SYS_CLOCK_TICKS_PER_SEC;
    zassert_equal(microsal::clock_utils::ms_to_ticks(microsal::milliseconds{1000}), hz);
    zassert_equal(microsal::clock_utils::ticks_to_ms(hz).count(), 1000);
    zassert_equal(microsal::clock_utils::ms_to_ticks(microsal::milliseconds{20}), (20ULL * hz + 999U) / 1000U);
}

ZTEST(osal_clock, test_high_resolution_clock)
{
    auto before = microsal::high_resolution_clock::now();
    microsal::thread::sleep_for(microsal::milliseconds{5});
    auto after = microsal::high_resolution_clock::now();
    zassert_true(after >= before, "high-resolution clock should be monotonic");

    const auto resolution = microsal::high_resolution_clock::resolution();
    zassert_true(resolution.count() > 0, "high-resolution resolution should be positive");

    const auto tick_resolution =
        std::chrono::duration_cast<microsal::nanoseconds>(microsal::microseconds{osal_clock_tick_period_us()});
    if constexpr (microsal::high_resolution_clock::is_supported)
    {
        zassert_true(resolution <= tick_resolution,
                     "native high-resolution source should not report a coarser resolution than the OSAL tick");
    }
    else
    {
        zassert_true(resolution >= tick_resolution && resolution >= microsal::milliseconds{1},
                     "fallback resolution cannot be finer than the tick or millisecond uptime");
    }
}

ZTEST_SUITE(osal_clock, NULL, NULL, NULL, NULL, NULL);

// =========================================================================
// IRQ Mask Guard
// =========================================================================

static_assert(microsal::irq_mask_guard::is_supported);

ZTEST(osal_irq_mask_guard, test_construction)
{
    microsal::irq_mask_guard guard;
    zassert_true(guard.active(), "irq_mask_guard should acquire a Zephyr IRQ key");
}

ZTEST(osal_irq_mask_guard, test_nested_scopes)
{
    microsal::irq_mask_guard outer;
    zassert_true(outer.active(), NULL);

    {
        microsal::irq_mask_guard inner;
        zassert_true(inner.active(), NULL);
        zassert_true(outer.active(), NULL);
    }

    zassert_true(outer.active(), NULL);
}

ZTEST_SUITE(osal_irq_mask_guard, NULL, NULL, NULL, NULL, NULL);

// =========================================================================
// Mutex
// =========================================================================

ZTEST(osal_mutex, test_construction)
{
    microsal::mutex m;
    zassert_true(m.valid(), "mutex construction should succeed");
}

ZTEST(osal_mutex, test_lock_unlock)
{
    microsal::mutex m;
    zassert_true(m.valid(), NULL);
    m.lock();
    m.unlock();
}

ZTEST(osal_mutex, test_try_lock)
{
    microsal::mutex m;
    zassert_true(m.valid(), NULL);
    zassert_true(m.try_lock(), "try_lock on unlocked mutex should succeed");
    m.unlock();
}

ZTEST(osal_mutex, test_recursive)
{
    microsal::mutex m{microsal::mutex_type::recursive};
    zassert_true(m.valid(), "recursive mutex construction should succeed");
    m.lock();
    // Zephyr k_mutex is inherently recursive, second lock should not deadlock.
    zassert_true(m.try_lock(), "recursive lock should succeed from same thread");
    m.unlock();
    m.unlock();
}

ZTEST(osal_mutex, test_config_construction)
{
    const microsal::mutex_config cfg{microsal::mutex_type::normal};
    microsal::mutex              m{cfg};
    zassert_true(m.valid(), "config-constructed mutex should be valid");
    zassert_true(m.try_lock(), NULL);
    m.unlock();
}

ZTEST(osal_mutex, test_lock_guard)
{
    microsal::mutex m;
    zassert_true(m.valid(), NULL);
    {
        microsal::mutex::lock_guard guard{m};
        // Guard should hold the lock — destructor releases.
    }
    zassert_true(m.try_lock(), "mutex should be free after guard destroyed");
    m.unlock();
}

ZTEST_SUITE(osal_mutex, NULL, NULL, NULL, NULL, NULL);

// =========================================================================
// Semaphore
// =========================================================================

ZTEST(osal_semaphore, test_binary_construction)
{
    microsal::semaphore s{microsal::semaphore_type::binary, 0U};
    zassert_true(s.valid(), "binary semaphore construction should succeed");
}

ZTEST(osal_semaphore, test_finite_timeout_uses_kernel_ticks)
{
    microsal::semaphore s{microsal::semaphore_type::binary, 0U};
    const auto          before = k_uptime_get();
    zassert_false(s.take_for(microsal::milliseconds{80}), "empty semaphore must time out");
    const auto elapsed = k_uptime_get() - before;
    zassert_true(elapsed >= 70, "timeout must not reinterpret kernel ticks as milliseconds");
    zassert_true(elapsed < 500, "finite timeout must remain bounded");
}

ZTEST(osal_semaphore, test_binary_give_take)
{
    microsal::semaphore s{microsal::semaphore_type::binary, 0U};
    zassert_true(s.valid(), NULL);
    s.give();
    zassert_true(s.try_take(), "take after give should succeed");
}

ZTEST(osal_semaphore, test_counting)
{
    microsal::semaphore s{microsal::semaphore_type::counting, 0U, 5U};
    zassert_true(s.valid(), NULL);

    s.give();
    s.give();
    s.give();

    zassert_true(s.try_take(), NULL);
    zassert_true(s.try_take(), NULL);
    zassert_true(s.try_take(), NULL);
    zassert_false(s.try_take(), "should be empty after 3 takes");
}

ZTEST(osal_semaphore, test_counting_initial)
{
    microsal::semaphore s{microsal::semaphore_type::counting, 2U, 5U};
    zassert_true(s.valid(), NULL);

    zassert_true(s.try_take(), "initial_count=2, first take");
    zassert_true(s.try_take(), "initial_count=2, second take");
    zassert_false(s.try_take(), "should be empty");
}

ZTEST(osal_semaphore, test_config_construction)
{
    const microsal::semaphore_config cfg{microsal::semaphore_type::counting, 1U, 10U};
    microsal::semaphore              s{cfg};
    zassert_true(s.valid(), NULL);
    zassert_true(s.try_take(), "config-constructed semaphore should have initial count");
    zassert_false(s.try_take(), NULL);
}

ZTEST(osal_semaphore, test_take_for_timeout)
{
    microsal::semaphore s{microsal::semaphore_type::binary, 0U};
    zassert_true(s.valid(), NULL);
    // Should time out — no one gives.
    zassert_false(s.take_for(microsal::milliseconds{20}), "take_for should timeout");
}

ZTEST_SUITE(osal_semaphore, NULL, NULL, NULL, NULL, NULL);

// =========================================================================
// Queue
// =========================================================================

ZTEST(osal_queue, test_construction)
{
    microsal::queue<uint32_t, 4> q;
    zassert_true(q.valid(), "queue construction should succeed");
}

ZTEST(osal_queue, test_starts_empty)
{
    microsal::queue<uint32_t, 4> q;
    zassert_true(q.valid(), NULL);
    zassert_true(q.empty(), NULL);
    zassert_false(q.full(), NULL);
    zassert_equal(q.count(), 0U, NULL);
    zassert_equal(q.free_slots(), 4U, NULL);
}

ZTEST(osal_queue, test_send_receive)
{
    microsal::queue<uint32_t, 4> q;
    zassert_true(q.valid(), NULL);

    zassert_true(q.send(42U).ok(), "send should succeed");
    zassert_equal(q.count(), 1U, NULL);

    uint32_t val = 0;
    zassert_true(q.receive(val).ok(), "receive should succeed");
    zassert_equal(val, 42U, "received value should match");
    zassert_true(q.empty(), NULL);
}

ZTEST(osal_queue, test_fifo_order)
{
    microsal::queue<uint32_t, 4> q;
    zassert_true(q.valid(), NULL);

    zassert_true(q.send(1U).ok(), NULL);
    zassert_true(q.send(2U).ok(), NULL);
    zassert_true(q.send(3U).ok(), NULL);

    uint32_t val = 0;
    zassert_true(q.receive(val).ok(), NULL);
    zassert_equal(val, 1U, NULL);
    zassert_true(q.receive(val).ok(), NULL);
    zassert_equal(val, 2U, NULL);
    zassert_true(q.receive(val).ok(), NULL);
    zassert_equal(val, 3U, NULL);
}

ZTEST(osal_queue, test_full_detection)
{
    microsal::queue<uint32_t, 2> q;
    zassert_true(q.valid(), NULL);

    zassert_true(q.send(1U).ok(), NULL);
    zassert_true(q.send(2U).ok(), NULL);
    zassert_true(q.full(), "queue should be full after 2/2 sends");
}

ZTEST_SUITE(osal_queue, NULL, NULL, NULL, NULL, NULL);

// =========================================================================
// Bus + Signal
// =========================================================================

static std::atomic<std::uint32_t> g_bus_observer_last{0U};
static std::atomic<std::size_t>   g_bus_observer_calls{0U};

static void reset_bus_observer_state() noexcept
{
    g_bus_observer_last.store(0U, std::memory_order_relaxed);
    g_bus_observer_calls.store(0U, std::memory_order_relaxed);
}

static void zephyr_bus_observer(const std::uint32_t& value) noexcept
{
    g_bus_observer_last.store(value, std::memory_order_relaxed);
    g_bus_observer_calls.fetch_add(1U, std::memory_order_relaxed);
}

ZTEST(osal_bus_layer, test_channel_send_receive)
{
    microsal::osal_bus<std::uint32_t, 4U, microsal::bus_backend_zephyr> channel;
    zassert_true(channel.valid(), "channel construction should succeed");
    zassert_true(channel.try_send(42U), "try_send should succeed");

    std::uint32_t value = 0U;
    zassert_true(channel.try_receive(value), "try_receive should succeed");
    zassert_equal(value, 42U, NULL);
}

ZTEST(osal_bus_layer, test_signal_publish_receive)
{
    microsal::osal_signal<std::uint32_t, 4U, 4U, microsal::bus_backend_zephyr> topic;
    microsal::subscriber_id                                                    sub{microsal::invalid_subscriber_id};

    zassert_true(topic.subscribe(sub), "subscribe should succeed");
    zassert_true(topic.publish(77U), "publish should reach the subscriber");

    std::uint32_t value = 0U;
    zassert_true(topic.try_receive(sub, value), "subscriber should receive the message");
    zassert_equal(value, 77U, NULL);
    zassert_true(topic.unsubscribe(sub), "unsubscribe should succeed");
}

ZTEST(osal_bus_layer, test_signal_slot_reuse_clears_stale_messages)
{
    microsal::osal_signal<std::uint32_t, 2U, 2U, microsal::bus_backend_zephyr> topic;
    microsal::subscriber_id                                                    first{microsal::invalid_subscriber_id};

    zassert_true(topic.subscribe(first), "initial subscribe should succeed");
    zassert_true(topic.publish(17U), "publish should enqueue for the subscriber");
    zassert_true(topic.unsubscribe(first), "unsubscribe should succeed");

    microsal::subscriber_id reused{microsal::invalid_subscriber_id};
    zassert_true(topic.subscribe(reused), "reused subscribe should succeed");
    zassert_not_equal(reused, first, "reused slot must get a fresh subscriber token");

    std::uint32_t value = 0U;
    zassert_false(topic.try_receive(first, value), "stale subscriber token should be rejected");
    zassert_false(topic.try_receive(reused, value), "reused slot should not inherit stale messages");

    zassert_true(topic.publish(23U), "publish should reach the active subscriber");
    zassert_false(topic.try_receive(first, value), "stale subscriber token must stay invalid");
    zassert_true(topic.try_receive(reused, value), "fresh subscriber token should receive new messages");
    zassert_equal(value, 23U, NULL);
    zassert_true(topic.unsubscribe(reused), NULL);
}

ZTEST(osal_bus_layer, test_premium_queue_and_observer)
{
    reset_bus_observer_state();

    microsal::osal_signal_premium<std::uint32_t, 4U, 4U, microsal::bus_backend_zephyr> topic;
    microsal::subscriber_id sub{microsal::invalid_subscriber_id};

    zassert_true(topic.subscribe(sub), NULL);
    zassert_true(topic.subscribe_observer(zephyr_bus_observer), NULL);
    zassert_equal(topic.observer_count(), 1U, NULL);
    zassert_true(topic.publish(123U), NULL);

    std::uint32_t value = 0U;
    zassert_true(topic.try_receive(sub, value), NULL);
    zassert_equal(value, 123U, NULL);
    zassert_equal(g_bus_observer_calls.load(std::memory_order_relaxed), 1U, NULL);
    zassert_equal(g_bus_observer_last.load(std::memory_order_relaxed), 123U, NULL);
    zassert_true(topic.unsubscribe_observer(zephyr_bus_observer), NULL);
    zassert_equal(topic.observer_count(), 0U, NULL);
}

ZTEST(osal_bus_layer, test_capabilities)
{
    static_assert(microsal::native_pubsub_backend<microsal::bus_backend_zephyr>);
    static_assert(microsal::native_observer_backend<microsal::bus_backend_zephyr>);
    static_assert(!microsal::zero_copy_backend<microsal::bus_backend_zephyr>);
    static_assert(!microsal::native_routing_backend<microsal::bus_backend_zephyr>);
    zassert_true(true, NULL);
}

ZTEST_SUITE(osal_bus_layer, NULL, NULL, NULL, NULL, NULL);

// =========================================================================
// Mailbox
// =========================================================================

static microsal::mailbox<uint32_t>* g_xthread_mailbox = nullptr;

static void xthread_mailbox_producer(void*)
{
    microsal::thread::sleep_for(microsal::milliseconds{20});
    if (g_xthread_mailbox != nullptr)
    {
        (void)g_xthread_mailbox->send(99U);
    }
}

ZTEST(osal_mailbox, test_construction)
{
    microsal::mailbox<uint32_t> mb;
    zassert_true(mb.valid(), "mailbox construction should succeed");
    zassert_true(mb.empty(), NULL);
    zassert_equal(mb.count(), 0U, NULL);
}

ZTEST(osal_mailbox, test_send_receive)
{
    microsal::mailbox<uint32_t> mb;
    zassert_true(mb.valid(), NULL);

    zassert_true(mb.send(42U).ok(), "send should succeed");
    zassert_true(mb.full(), NULL);

    uint32_t value = 0U;
    zassert_true(mb.receive(value).ok(), "receive should succeed");
    zassert_equal(value, 42U, NULL);
    zassert_true(mb.empty(), NULL);
}

ZTEST(osal_mailbox, test_full_detection_and_aliases)
{
    microsal::mailbox<uint32_t> mb;
    zassert_true(mb.valid(), NULL);

    zassert_true(mb.post(7U).ok(), NULL);
    zassert_false(mb.try_post(8U), NULL);

    uint32_t peeked = 0U;
    zassert_true(mb.peek(peeked), NULL);
    zassert_equal(peeked, 7U, NULL);
    zassert_equal(mb.count(), 1U, NULL);
}

ZTEST(osal_mailbox, test_cross_thread_send_receive)
{
    microsal::mailbox<uint32_t> mb;
    zassert_true(mb.valid(), NULL);
    g_xthread_mailbox = &mb;

    microsal::thread        t;
    microsal::thread_config cfg{};
    cfg.entry       = xthread_mailbox_producer;
    cfg.arg         = nullptr;
    cfg.stack       = z_xthread_stack;
    cfg.stack_bytes = K_THREAD_STACK_SIZEOF(z_xthread_stack);
    cfg.name        = "z_mb_prod";
    zassert_true(t.create(cfg).ok(), NULL);

    uint32_t value = 0U;
    zassert_true(mb.receive(value).ok(), NULL);
    zassert_equal(value, 99U, NULL);
    zassert_true(t.join().ok(), NULL);
    g_xthread_mailbox = nullptr;
}

ZTEST_SUITE(osal_mailbox, NULL, NULL, NULL, NULL, NULL);

// =========================================================================
// Thread
// =========================================================================

static std::atomic_bool g_thread_ran{false};

static void thread_entry_basic(void*)
{
    g_thread_ran.store(true, std::memory_order_release);
}

ZTEST(osal_thread, test_default_not_valid)
{
    microsal::thread t;
    zassert_false(t.valid(), "default-constructed thread should not be valid");
}

ZTEST(osal_thread, test_create_join)
{
    g_thread_ran.store(false, std::memory_order_relaxed);

    microsal::thread        t;
    microsal::thread_config cfg{};
    cfg.entry       = thread_entry_basic;
    cfg.arg         = nullptr;
    cfg.stack       = z_test_stack;
    cfg.stack_bytes = K_THREAD_STACK_SIZEOF(z_test_stack);
    cfg.name        = "z_basic";
    zassert_true(t.create(cfg).ok(), "thread create should succeed");
    zassert_true(t.valid(), NULL);

    zassert_true(t.join().ok(), "join should succeed");
    zassert_true(g_thread_ran.load(std::memory_order_acquire), "thread entry should have executed");
}

ZTEST(osal_thread, test_yield_no_crash)
{
    microsal::thread::yield();
    zassert_true(true, "yield should not crash");
}

ZTEST(osal_thread, test_detach_preserves_joinable_handle)
{
    microsal::thread        t;
    microsal::thread_config cfg{};
    cfg.entry       = [](void*) { k_sleep(K_MSEC(80)); };
    cfg.stack       = z_test_stack;
    cfg.stack_bytes = K_THREAD_STACK_SIZEOF(z_test_stack);
    zassert_true(t.create(cfg).ok(), NULL);
    zassert_equal(t.detach().code(), microsal::error_code::not_supported, NULL);
    zassert_true(t.valid(), "unsupported detach must retain TCB ownership");
    zassert_true(t.join().ok(), NULL);
}

ZTEST(osal_thread, test_sleep_for)
{
    auto t1 = microsal::monotonic_clock::now();
    microsal::thread::sleep_for(microsal::milliseconds{30});
    auto t2      = microsal::monotonic_clock::now();
    auto elapsed = std::chrono::duration_cast<microsal::milliseconds>(t2 - t1);
    zassert_true(elapsed.count() >= 20, "sleep_for should have waited >= 20 ms");
}

ZTEST(osal_thread, test_stack_low_watermark)
{
    if constexpr (!microsal::thread::supports_stack_watermark)
    {
        std::size_t unused = 0U;
        zassert_equal(static_cast<int>(microsal::this_thread::stack_low_watermark_bytes(unused).code()),
                      static_cast<int>(microsal::error_code::not_supported),
                      "stack watermark should report not_supported when unavailable");
        return;
    }

    microsal::semaphore ready{microsal::semaphore_type::binary, 0U};
    microsal::semaphore release{microsal::semaphore_type::binary, 0U};
    zassert_true(ready.valid(), NULL);
    zassert_true(release.valid(), NULL);

    struct ctx_t
    {
        microsal::semaphore* ready;
        microsal::semaphore* release;
    } ctx{&ready, &release};

    microsal::thread        t;
    microsal::thread_config cfg{};
    cfg.entry = [](void* arg)
    {
        auto* c = static_cast<ctx_t*>(arg);
        c->ready->give();
        (void)c->release->take();
    };
    cfg.arg         = &ctx;
    cfg.stack       = z_xthread_stack;
    cfg.stack_bytes = K_THREAD_STACK_SIZEOF(z_xthread_stack);
    cfg.name        = "z_stackdiag";
    zassert_true(t.create(cfg).ok(), "thread create should succeed");
    zassert_true(ready.take_for(microsal::milliseconds{2000}), "worker should signal readiness");

    std::size_t current_unused = 0U;
    std::size_t worker_unused  = 0U;
    zassert_true(microsal::this_thread::stack_low_watermark_bytes(current_unused).ok(),
                 "current thread stack query should succeed");
    zassert_true(t.stack_low_watermark_bytes(worker_unused).ok(), "worker stack query should succeed");
    zassert_true(current_unused > 0U, "current thread should report free stack bytes");
    zassert_true(worker_unused > 0U, "worker thread should report free stack bytes");

    release.give();
    zassert_true(t.join().ok(), "join should succeed");
}

ZTEST(osal_thread, test_introspection)
{
    zassert_true(microsal::this_thread::get_id() != microsal::INVALID_THREAD_ID,
                 "current thread id should be available on Zephyr");

    microsal::priority_t current_priority = microsal::PRIORITY_LOWEST;
    zassert_true(microsal::this_thread::get_priority(current_priority).ok(),
                 "current thread priority query should succeed");
    zassert_true(current_priority >= microsal::PRIORITY_LOWEST, NULL);
    zassert_true(current_priority <= microsal::PRIORITY_HIGHEST, NULL);

    if constexpr (microsal::thread::supports_current_cpu)
    {
        std::uint32_t cpu = 0U;
        zassert_true(microsal::this_thread::get_cpu(cpu).ok(), "current cpu query should succeed");
    }

    microsal::semaphore ready{microsal::semaphore_type::binary, 0U};
    microsal::semaphore release{microsal::semaphore_type::binary, 0U};
    zassert_true(ready.valid(), NULL);
    zassert_true(release.valid(), NULL);

    struct ctx_t
    {
        microsal::semaphore*   ready;
        microsal::semaphore*   release;
        microsal::thread_id_t* worker_id;
    };

    microsal::thread_id_t worker_id = microsal::INVALID_THREAD_ID;
    ctx_t                 ctx{&ready, &release, &worker_id};

    microsal::thread        t;
    microsal::thread_config cfg{};
    cfg.entry = [](void* arg)
    {
        auto* c       = static_cast<ctx_t*>(arg);
        *c->worker_id = microsal::this_thread::get_id();
        c->ready->give();
        (void)c->release->take();
    };
    cfg.arg         = &ctx;
    cfg.priority    = microsal::PRIORITY_NORMAL;
    cfg.stack       = z_xthread_stack;
    cfg.stack_bytes = K_THREAD_STACK_SIZEOF(z_xthread_stack);
    cfg.name        = "z_introspect";
    zassert_true(t.create(cfg).ok(), "thread create should succeed");
    zassert_true(ready.take_for(microsal::milliseconds{2000}), "worker should signal readiness");

    zassert_true(t.id() != microsal::INVALID_THREAD_ID, "worker id should be available");
    zassert_equal(t.id(), worker_id, "worker thread id should match the running thread token");

    microsal::priority_t worker_priority = microsal::PRIORITY_LOWEST;
    zassert_true(t.get_priority(worker_priority).ok(), "worker priority query should succeed");
    zassert_true(worker_priority >= microsal::PRIORITY_LOWEST, NULL);
    zassert_true(worker_priority <= microsal::PRIORITY_HIGHEST, NULL);

    if constexpr (microsal::thread_affinity_query_capability<microsal::active_backend>::value)
    {
        microsal::affinity_t current_affinity = microsal::AFFINITY_ANY;
        microsal::affinity_t worker_affinity  = microsal::AFFINITY_ANY;
        zassert_true(microsal::this_thread::get_affinity(current_affinity).ok(),
                     "current affinity query should succeed");
        zassert_true(t.get_affinity(worker_affinity).ok(), "worker affinity query should succeed");
    }

    release.give();
    zassert_true(t.join().ok(), "join should succeed");
}

ZTEST(osal_thread, test_priority_round_trip_and_clamp)
{
    constexpr int zmax = CONFIG_NUM_PREEMPT_PRIORITIES - 1;
    if (zmax <= 0)
    {
        ztest_test_skip();
        return;
    }

    microsal::semaphore ready{microsal::semaphore_type::binary, 0U};
    microsal::semaphore release{microsal::semaphore_type::binary, 0U};
    zassert_true(ready.valid(), NULL);
    zassert_true(release.valid(), NULL);

    struct ctx_t
    {
        microsal::semaphore* ready;
        microsal::semaphore* release;
        k_tid_t              tid;
    };
    ctx_t ctx{&ready, &release, nullptr};

    microsal::thread        t;
    microsal::thread_config cfg{};
    cfg.entry = [](void* arg)
    {
        auto* c = static_cast<ctx_t*>(arg);
        c->tid  = k_current_get();
        c->ready->give();
        (void)c->release->take();
    };
    cfg.arg         = &ctx;
    cfg.priority    = microsal::PRIORITY_NORMAL;
    cfg.stack       = z_xthread_stack;
    cfg.stack_bytes = K_THREAD_STACK_SIZEOF(z_xthread_stack);
    cfg.name        = "z_priority";
    zassert_true(t.create(cfg).ok(), "thread create should succeed");
    zassert_true(ready.take_for(microsal::milliseconds{2000}), "worker should signal readiness");

    int                  levels   = 0;
    microsal::priority_t previous = -1;
    for (microsal::priority_t priority = microsal::PRIORITY_LOWEST; priority <= microsal::PRIORITY_HIGHEST; ++priority)
    {
        zassert_true(t.set_priority(priority).ok(), "set_priority(%d) should succeed", priority);
        const int native = k_thread_priority_get(ctx.tid);

        microsal::priority_t readback = -1;
        zassert_true(t.get_priority(readback).ok(), NULL);
        zassert_true(readback <= priority, "readback %d should be the smallest value of the level of %d", readback,
                     priority);
        zassert_true(t.set_priority(readback).ok(), NULL);
        zassert_equal(k_thread_priority_get(ctx.tid), native,
                      "set_priority(get_priority()) moved priority %d off native level %d", priority, native);

        microsal::priority_t again = -1;
        zassert_true(t.get_priority(again).ok(), NULL);
        zassert_equal(again, readback, NULL);
        if (readback != previous)
        {
            ++levels;
            previous = readback;
        }
    }
    zassert_equal(levels, zmax + 1, "every preemptive Zephyr level should be reachable");

    zassert_true(t.set_priority(microsal::PRIORITY_HIGHEST + 45).ok(), NULL);
    zassert_equal(k_thread_priority_get(ctx.tid), 0, "values above HIGHEST clamp to the most urgent preemptive level");
    zassert_true(t.set_priority(microsal::PRIORITY_LOWEST - 5).ok(), NULL);
    zassert_equal(k_thread_priority_get(ctx.tid), zmax, "values below LOWEST clamp to the least urgent level");

    release.give();
    zassert_true(t.join().ok(), "join should succeed");
}

ZTEST_SUITE(osal_thread, NULL, NULL, NULL, NULL, NULL);

// =========================================================================
// Timer
// =========================================================================

static std::atomic<std::uint32_t> g_timer_count{0U};

static void timer_callback_ztest(void*)
{
    (void)g_timer_count.fetch_add(1U, std::memory_order_relaxed);
}

ZTEST(osal_timer, test_construction)
{
    microsal::timer t{timer_callback_ztest, nullptr, microsal::milliseconds{100}};
    zassert_true(t.valid(), "timer construction should succeed");
    zassert_true(t.close().ok(), "a never-started timer must be reclaimable from a thread");
    zassert_false(t.valid(), "close must release the handle");
}

ZTEST(osal_timer, test_one_shot_fires)
{
    g_timer_count.store(0U, std::memory_order_relaxed);
    microsal::timer t{timer_callback_ztest, nullptr, microsal::milliseconds{30}, microsal::timer_mode::one_shot};
    zassert_true(t.valid(), NULL);

    zassert_true(t.start().ok(), NULL);
    microsal::thread::sleep_for(microsal::milliseconds{200});
    (void)t.stop();

    zassert_equal(g_timer_count.load(std::memory_order_relaxed), 1U, "one-shot timer should fire exactly once");
}

ZTEST(osal_timer, test_periodic_fires_multiple)
{
    g_timer_count.store(0U, std::memory_order_relaxed);
    microsal::timer t{timer_callback_ztest, nullptr, microsal::milliseconds{25}, microsal::timer_mode::periodic};
    zassert_true(t.valid(), NULL);

    zassert_true(t.start().ok(), NULL);
    microsal::thread::sleep_for(microsal::milliseconds{200});
    (void)t.stop();

    zassert_true(g_timer_count.load(std::memory_order_relaxed) >= 2U,
                 "periodic timer should fire >= 2 times in 200 ms");
}

ZTEST(osal_timer, test_config_construction)
{
    g_timer_count.store(0U, std::memory_order_relaxed);
    const microsal::timer_config cfg{timer_callback_ztest, nullptr, microsal::milliseconds{30},
                                     microsal::timer_mode::one_shot, "cfg_tmr"};
    microsal::timer              t{cfg};
    zassert_true(t.valid(), "config-constructed timer should be valid");

    zassert_true(t.start().ok(), NULL);
    microsal::thread::sleep_for(microsal::milliseconds{200});
    (void)t.stop();
    zassert_equal(g_timer_count.load(std::memory_order_relaxed), 1U, NULL);
}

ZTEST(osal_timer, test_set_period_preserves_one_shot_and_restart_period)
{
    g_timer_count.store(0U, std::memory_order_relaxed);
    microsal::timer t{timer_callback_ztest, nullptr, microsal::milliseconds{5000}, microsal::timer_mode::one_shot};
    zassert_true(t.valid(), NULL);
    zassert_true(t.set_period(microsal::milliseconds{20}).ok(), NULL);
    k_sleep(K_MSEC(160));
    zassert_equal(g_timer_count.load(std::memory_order_relaxed), 0U, "period change must not start an inactive timer");
    zassert_true(t.start().ok(), NULL);
    k_sleep(K_MSEC(160));
    zassert_equal(g_timer_count.load(std::memory_order_relaxed), 1U, "start must use the updated one-shot period");
    zassert_true(t.start().ok(), NULL);
    k_sleep(K_MSEC(160));
    zassert_equal(g_timer_count.load(std::memory_order_relaxed), 2U, "restart must use the updated period");
}

ZTEST(osal_timer, test_active_period_change_preserves_one_shot)
{
    g_timer_count.store(0U, std::memory_order_relaxed);
    microsal::timer t{timer_callback_ztest, nullptr, microsal::milliseconds{5000}, microsal::timer_mode::one_shot};
    zassert_true(t.valid(), NULL);
    zassert_true(t.start().ok(), NULL);
    zassert_true(t.set_period(microsal::milliseconds{20}).ok(), NULL);
    k_sleep(K_MSEC(160));
    zassert_equal(g_timer_count.load(std::memory_order_relaxed), 1U,
                  "active period change must preserve one-shot mode");
}

ZTEST_SUITE(osal_timer, NULL, NULL, NULL, NULL, NULL);

// =========================================================================
// Event Flags
// =========================================================================

ZTEST(osal_event_flags, test_construction)
{
    microsal::event_flags ef;
    zassert_true(ef.valid(), "event_flags construction should succeed");
}

ZTEST(osal_event_flags, test_set_and_get)
{
    microsal::event_flags ef;
    zassert_true(ef.valid(), NULL);

    zassert_true(ef.set(0x05).ok(), "set should succeed");
    microsal::event_bits_t bits = ef.get();
    zassert_equal(bits & 0x05, 0x05U, "bits 0 and 2 should be set");
}

ZTEST(osal_event_flags, test_clear)
{
    microsal::event_flags ef;
    zassert_true(ef.valid(), NULL);

    zassert_true(ef.set(0x0F).ok(), NULL);
    zassert_true(ef.clear(0x03).ok(), NULL);
    microsal::event_bits_t bits = ef.get();
    zassert_equal(bits & 0x0F, 0x0CU, "bits 0,1 should be cleared");
}

ZTEST(osal_event_flags, test_wait_any_immediate)
{
    microsal::event_flags ef;
    zassert_true(ef.valid(), NULL);

    zassert_true(ef.set(0x01).ok(), NULL);
    microsal::event_bits_t actual = 0;
    auto                   r      = ef.wait_any(0x01, &actual, true, microsal::milliseconds{100});
    zassert_true(r.ok(), "wait_any should succeed when bits are already set");
    zassert_true((actual & 0x01) != 0, NULL);
}

ZTEST_SUITE(osal_event_flags, NULL, NULL, NULL, NULL, NULL);

struct zephyr_isr_primitive_context
{
    microsal::event_flags       events;
    microsal::stream_buffer<16> stream;
    microsal::semaphore         permit{microsal::semaphore_type::binary, 0U};
    std::atomic<bool>           was_isr{false};
    std::atomic<bool>           bounded_give{false};
    std::atomic<bool>           event_succeeded{false};
    std::atomic<bool>           stream_succeeded{false};
};

static K_SEM_DEFINE(z_isr_primitive_done, 0, 1);

static void zephyr_isr_primitive_timer(struct k_timer* timer)
{
    auto* context = static_cast<zephyr_isr_primitive_context*>(k_timer_user_data_get(timer));
    context->was_isr.store(k_is_in_isr(), std::memory_order_relaxed);
    context->bounded_give.store(context->permit.checked_isr_give().ok() &&
                                    context->permit.checked_isr_give() == microsal::error_code::overflow,
                                std::memory_order_relaxed);
    context->event_succeeded.store(context->events.set_isr(0x01U).ok(), std::memory_order_relaxed);
    constexpr std::uint8_t value = 0x5AU;
    context->stream_succeeded.store(context->stream.send_isr(&value, sizeof(value)).ok(), std::memory_order_relaxed);
    k_sem_give(&z_isr_primitive_done);
}

// On SMP the kernel can still access the timer after the expiry callback signals completion.
static K_TIMER_DEFINE(z_isr_primitive_timer, zephyr_isr_primitive_timer, nullptr);

ZTEST(osal_isr_context, test_timer_isr_can_set_event_and_send_stream_data)
{
    if constexpr (!microsal::active_capabilities::has_isr_event_flags ||
                  !microsal::active_capabilities::has_isr_stream_buffer ||
                  !microsal::active_capabilities::has_isr_semaphore)
    {
        ztest_test_skip();
        return;
    }

    // A timed-out test must not release objects an in-flight callback can still touch.
    static zephyr_isr_primitive_context context;
    zassert_true(context.events.valid(), NULL);
    zassert_true(context.stream.valid(), NULL);
    zassert_true(context.permit.valid(), NULL);
    zassert_is_null(k_timer_user_data_get(&z_isr_primitive_timer), "Previous ISR test did not complete");
    k_timer_user_data_set(&z_isr_primitive_timer, &context);
    k_timer_start(&z_isr_primitive_timer, K_MSEC(10), K_NO_WAIT);

    microsal::event_bits_t observed    = 0U;
    const auto             wait_status = context.events.wait_any(0x01U, &observed, true, microsal::milliseconds{1000});
    std::uint8_t           received    = 0U;
    const auto bytes = context.stream.receive_for(&received, sizeof(received), microsal::milliseconds{1000});
    if (k_sem_take(&z_isr_primitive_done, K_SECONDS(1)) != 0)
    {
        // Leave the context attached so a repeat cannot consume this callback's late signal.
        k_timer_stop(&z_isr_primitive_timer);
        zassert_unreachable("Timer callback did not finish publishing its results");
        return;
    }
    k_timer_user_data_set(&z_isr_primitive_timer, nullptr);

    zassert_true(wait_status.ok(), "ISR event set should wake a thread-context waiter");
    zassert_equal(observed, 0x01U, NULL);
    zassert_equal(bytes, 1U, "ISR stream send should wake a thread-context receiver");
    zassert_equal(received, 0x5AU, NULL);
    zassert_true(context.was_isr.load(std::memory_order_relaxed),
                 "Zephyr timer expiry callback must execute in interrupt context");
    zassert_true(context.bounded_give.load(std::memory_order_relaxed), "ISR give must reject binary overflow");
    zassert_true(context.permit.try_take() && !context.permit.try_take(), "exactly one ISR permit");
    zassert_true(context.event_succeeded.load(std::memory_order_relaxed), "ISR event set should succeed");
    zassert_true(context.stream_succeeded.load(std::memory_order_relaxed), "ISR stream send should succeed");
}

ZTEST_SUITE(osal_isr_context, NULL, NULL, NULL, NULL, NULL);

// =========================================================================
// Condition Variable
// =========================================================================

ZTEST(osal_condvar, test_construction)
{
    microsal::condvar cv;
    zassert_true(cv.valid(), "condvar construction should succeed");
}

ZTEST(osal_condvar, test_notify_without_waiters)
{
    microsal::condvar cv;
    zassert_true(cv.valid(), NULL);
    // notify_one/notify_all return void — just ensure they don't crash.
    cv.notify_one();
    cv.notify_all();
    zassert_true(true, "notify with no waiters should not crash");
}

ZTEST_SUITE(osal_condvar, NULL, NULL, NULL, NULL, NULL);

// =========================================================================
// Notification
// =========================================================================

static microsal::notification<2>* g_z_note = nullptr;
static std::atomic<std::uint32_t> g_z_note_value{0U};
static int                        g_z_c_delayable_count = 0;

static void zephyr_notification_waiter(void*)
{
    if (g_z_note != nullptr)
    {
        std::uint32_t value = 0U;
        if (g_z_note->wait(1U, microsal::milliseconds{2000}, &value).ok())
        {
            g_z_note_value.store(value, std::memory_order_release);
        }
    }
}

static void zephyr_c_delayable_cb(void* arg)
{
    auto* count = static_cast<int*>(arg);
    ++(*count);
}

ZTEST(osal_notification, test_notify_and_wait_round_trip)
{
    microsal::notification<2> note;
    zassert_true(note.valid(), NULL);
    g_z_note = &note;
    g_z_note_value.store(0U, std::memory_order_relaxed);

    microsal::thread        t;
    microsal::thread_config cfg{};
    cfg.entry       = zephyr_notification_waiter;
    cfg.arg         = nullptr;
    cfg.stack       = z_note_stack;
    cfg.stack_bytes = K_THREAD_STACK_SIZEOF(z_note_stack);
    cfg.name        = "z_note";
    zassert_true(t.create(cfg).ok(), NULL);

    microsal::thread::sleep_for(microsal::milliseconds{20});
    zassert_true(note.notify(0xCAFEU, microsal::notification_action::overwrite, 1U).ok(), NULL);
    zassert_true(t.join().ok(), NULL);
    zassert_equal(g_z_note_value.load(std::memory_order_acquire), 0xCAFEU, NULL);
    zassert_false(note.pending(1U), NULL);
    g_z_note = nullptr;
}

ZTEST(osal_notification, test_set_bits_increment_and_no_overwrite)
{
    microsal::notification<1> note;
    zassert_true(note.valid(), NULL);
    zassert_true(note.notify(0x01U, microsal::notification_action::overwrite, 0U).ok(), NULL);
    zassert_true(note.notify(0x04U, microsal::notification_action::set_bits, 0U).ok(), NULL);
    zassert_true(note.notify(0U, microsal::notification_action::increment, 0U).ok(), NULL);
    zassert_equal(note.peek(0U), 0x06U, NULL);
    zassert_equal(note.notify(0x08U, microsal::notification_action::no_overwrite, 0U).code(),
                  microsal::error_code::would_block, NULL);
}

ZTEST_SUITE(osal_notification, NULL, NULL, NULL, NULL, NULL);

// =========================================================================
// Work Queue
// =========================================================================

static std::atomic_bool g_wq_executed{false};

ZTEST(osal_work_queue, test_construction)
{
    microsal::work_queue wq{z_wq_stack, K_THREAD_STACK_SIZEOF(z_wq_stack), 8, "z_wq"};
    zassert_true(wq.valid(), "work_queue construction should succeed");
}

ZTEST(osal_work_queue, test_submit_and_flush)
{
    microsal::work_queue wq{z_wq_stack, K_THREAD_STACK_SIZEOF(z_wq_stack), 8, "z_wq"};
    zassert_true(wq.valid(), NULL);

    g_wq_executed.store(false, std::memory_order_relaxed);
    auto cb = [](void*) { g_wq_executed.store(true, std::memory_order_release); };
    zassert_true(wq.submit(cb).ok(), "submit should succeed");
    zassert_true(wq.flush(microsal::milliseconds{2000}).ok(), "flush should succeed");
    zassert_true(g_wq_executed.load(std::memory_order_acquire), "work item should have executed");
}

ZTEST(osal_work_queue, test_config_construction)
{
    const microsal::work_queue_config cfg{z_wq_stack, K_THREAD_STACK_SIZEOF(z_wq_stack), 8, "cfg_wq"};
    microsal::work_queue              wq{cfg};
    zassert_true(wq.valid(), "config-constructed work_queue should be valid");

    g_wq_executed.store(false, std::memory_order_relaxed);
    auto cb = [](void*) { g_wq_executed.store(true, std::memory_order_release); };
    zassert_true(wq.submit(cb).ok(), NULL);
    zassert_true(wq.flush(microsal::milliseconds{2000}).ok(), NULL);
    zassert_true(g_wq_executed.load(std::memory_order_acquire), NULL);
}

struct blocking_work_context
{
    struct k_sem entered;
    struct k_sem release;
};

static void blocking_work(void* arg)
{
    auto* ctx = static_cast<blocking_work_context*>(arg);
    k_sem_give(&ctx->entered);
    (void)k_sem_take(&ctx->release, K_FOREVER);
}

ZTEST(osal_work_queue, test_cancel_keeps_running_slot_owned)
{
    microsal::work_queue  wq{z_wq_stack, K_THREAD_STACK_SIZEOF(z_wq_stack), 1, "z_cancel"};
    blocking_work_context ctx{};
    k_sem_init(&ctx.entered, 0, 1);
    k_sem_init(&ctx.release, 0, 1);
    zassert_true(wq.submit(blocking_work, &ctx).ok(), NULL);
    zassert_equal(k_sem_take(&ctx.entered, K_SECONDS(1)), 0, NULL);
    const auto cancelled = wq.cancel_all();
    const auto pending   = wq.pending();
    const auto submitted = wq.submit([](void*) {});
    k_sem_give(&ctx.release);
    zassert_true(cancelled.ok(), NULL);
    zassert_equal(pending, 1U, "running work must retain its slot");
    zassert_equal(submitted.code(), microsal::error_code::overflow, "running slot must not be reused");
}

ZTEST(osal_work_queue, test_timed_out_flush_does_not_complete_later_flush)
{
    microsal::work_queue  wq{z_wq_stack, K_THREAD_STACK_SIZEOF(z_wq_stack), 4, "z_flush"};
    blocking_work_context ctx{};
    k_sem_init(&ctx.entered, 0, 1);
    k_sem_init(&ctx.release, 0, 1);
    zassert_true(wq.submit(blocking_work, &ctx).ok(), NULL);
    zassert_equal(k_sem_take(&ctx.entered, K_SECONDS(1)), 0, NULL);
    zassert_equal(wq.flush(microsal::milliseconds{20}).code(), microsal::error_code::timeout, NULL);
    k_sem_give(&ctx.release);
    // Leave the first flush's completion signal unread.
    k_sleep(K_MSEC(100));
    zassert_true(wq.submit(blocking_work, &ctx).ok(), NULL);
    zassert_equal(k_sem_take(&ctx.entered, K_SECONDS(1)), 0, NULL);
    const auto second = wq.flush(microsal::milliseconds{20});
    k_sem_give(&ctx.release);
    zassert_equal(second.code(), microsal::error_code::timeout, "stale flush signal must not report completion");
    zassert_true(wq.flush(microsal::milliseconds{1000}).ok(), NULL);
}

ZTEST(osal_work_queue, test_old_marker_during_later_flush_is_not_completion)
{
    microsal::work_queue  wq{z_wq_stack, K_THREAD_STACK_SIZEOF(z_wq_stack), 4, "z_marker"};
    blocking_work_context first{};
    blocking_work_context second{};
    k_sem_init(&first.entered, 0, 1);
    k_sem_init(&first.release, 0, 1);
    k_sem_init(&second.entered, 0, 1);
    k_sem_init(&second.release, 0, 1);
    zassert_true(wq.submit(blocking_work, &first).ok(), NULL);
    zassert_equal(k_sem_take(&first.entered, K_SECONDS(1)), 0, NULL);
    zassert_equal(wq.flush(microsal::milliseconds{20}).code(), microsal::error_code::timeout, NULL);
    zassert_true(wq.submit(blocking_work, &second).ok(), NULL);
    microsal::timer release_first{[](void* arg) { k_sem_give(static_cast<struct k_sem*>(arg)); }, &first.release,
                                  microsal::milliseconds{20}, microsal::timer_mode::one_shot};
    zassert_true(release_first.start().ok(), NULL);
    const auto result = wq.flush(microsal::milliseconds{100});
    k_sem_give(&first.release);
    k_sem_give(&second.release);
    zassert_equal(result.code(), microsal::error_code::timeout, "earlier marker cannot satisfy a newer flush");
    zassert_true(wq.flush(microsal::milliseconds{1000}).ok(), NULL);
}

ZTEST_SUITE(osal_work_queue, NULL, NULL, NULL, NULL, NULL);

struct pool_creation_context
{
    struct k_sem*                                 ready;
    struct k_sem*                                 release;
    microsal::active_traits::event_flags_handle_t event{};
    microsal::active_traits::condvar_handle_t     condvar{};
    microsal::active_traits::timer_handle_t       timer{};
    bool                                          valid{};
};

static void pool_creation_worker(void* arg)
{
    auto*      ctx = static_cast<pool_creation_context*>(arg);
    const auto ev  = osal_event_flags_create(&ctx->event);
    const auto cv  = osal_condvar_create(&ctx->condvar);
    const auto tm  = osal_timer_create(&ctx->timer, nullptr, [](void*) {}, ctx, 1U, false);
    ctx->valid     = ev.ok() && cv.ok() && tm.ok();
    k_sem_give(ctx->ready);
    (void)k_sem_take(ctx->release, K_FOREVER);
    (void)osal_timer_destroy(&ctx->timer);
    (void)osal_condvar_destroy(&ctx->condvar);
    (void)osal_event_flags_destroy(&ctx->event);
}

ZTEST(osal_pools, test_concurrent_creation_reserves_distinct_slots)
{
    struct k_sem ready
    {
    };
    struct k_sem release
    {
    };
    k_sem_init(&ready, 0, 2);
    k_sem_init(&release, 0, 2);
    pool_creation_context   first{&ready, &release};
    pool_creation_context   second{&ready, &release};
    microsal::thread        a;
    microsal::thread        b;
    microsal::thread_config cfg{};
    cfg.entry       = pool_creation_worker;
    cfg.arg         = &first;
    cfg.stack       = z_test_stack;
    cfg.stack_bytes = K_THREAD_STACK_SIZEOF(z_test_stack);
    zassert_true(a.create(cfg).ok(), NULL);
    cfg.arg         = &second;
    cfg.stack       = z_xthread_stack;
    cfg.stack_bytes = K_THREAD_STACK_SIZEOF(z_xthread_stack);
    zassert_true(b.create(cfg).ok(), NULL);
    zassert_equal(k_sem_take(&ready, K_SECONDS(1)), 0, NULL);
    zassert_equal(k_sem_take(&ready, K_SECONDS(1)), 0, NULL);
    const bool distinct = first.valid && second.valid && first.event.native != second.event.native &&
                          first.condvar.native != second.condvar.native && first.timer.native != second.timer.native;
    k_sem_give(&release);
    k_sem_give(&release);
    zassert_true(a.join().ok(), NULL);
    zassert_true(b.join().ok(), NULL);
    zassert_true(distinct, "concurrent creations must own distinct pool slots");
}

ZTEST(osal_pools, test_mutex_pool_exhaustion_and_recovery)
{
    constexpr std::size_t capacity = CONFIG_MICRO_OSAL_MUTEX_MAX;
    microsal::mutex       mutexes[capacity + 1U];

    for (std::size_t index = 0U; index < capacity; ++index)
    {
        zassert_true(mutexes[index].valid(), "all configured mutex slots should be available");
    }
    zassert_false(mutexes[capacity].valid(), "creation beyond the configured pool must fail");

    zassert_true(mutexes[0].close().ok(), "closing a live mutex should return its pool slot");
    microsal::mutex recovered;
    zassert_true(recovered.valid(), "a returned pool slot should be reusable");
    zassert_true(recovered.close().ok(), NULL);
}

ZTEST(osal_pools, test_queue_pool_exhaustion_and_recovery)
{
    constexpr std::size_t             capacity = CONFIG_MICRO_OSAL_QUEUE_MAX;
    microsal::queue<std::uint32_t, 1> queues[capacity + 1U];
    zassert_true(queues[capacity - 1U].try_send(42U));
    zassert_true(queues[capacity].initialization_status().code() == microsal::error_code::out_of_resources);
    zassert_true(queues[capacity - 1U].close().ok());

    microsal::queue<std::uint32_t, 1> recovered;
    std::uint32_t                     value{};
    zassert_true(recovered.valid());
    zassert_false(recovered.try_receive(value), "a reused queue must not expose the prior owner's messages");
    zassert_true(recovered.try_send(17U) && recovered.try_receive(value) && value == 17U);
}

ZTEST_SUITE(osal_pools, NULL, NULL, NULL, NULL, NULL);

// =========================================================================
// Delayable Work
// =========================================================================

static std::atomic<int> g_delayable_count{0};

ZTEST(osal_delayable_work, test_schedule_and_flush)
{
    if constexpr (!microsal::delayable_work::is_supported)
    {
        ztest_test_skip();
        return;
    }

    microsal::work_queue wq{z_wq_stack, K_THREAD_STACK_SIZEOF(z_wq_stack), 8U, "z_dwq"};
    zassert_true(wq.valid(), NULL);

    g_delayable_count.store(0, std::memory_order_relaxed);
    microsal::delayable_work work{wq, +[](void*) { (void)g_delayable_count.fetch_add(1, std::memory_order_relaxed); },
                                  nullptr, "z_dw"};
    zassert_true(work.valid(), NULL);
    zassert_true(work.schedule(microsal::milliseconds{25}).ok(), NULL);
    zassert_true(work.flush(microsal::milliseconds{2000}).ok(), NULL);
    zassert_equal(g_delayable_count.load(std::memory_order_relaxed), 1, NULL);
    zassert_false(work.pending(), NULL);
}

ZTEST(osal_delayable_work, test_unsupported_timer_reclamation_is_safe)
{
    if constexpr (microsal::delayable_work::is_supported)
    {
        ztest_test_skip();
        return;
    }

    microsal::work_queue     queue{z_wq_stack, K_THREAD_STACK_SIZEOF(z_wq_stack), 8U, "z_dw_unsupported"};
    microsal::delayable_work work{queue, +[](void*) {}, nullptr, "z_dw_unsupported"};
    zassert_true(queue.valid(), NULL);
    zassert_false(work.valid(), "non-reclaiming timer backends must not initialize delayable work");
    zassert_equal(work.schedule(microsal::milliseconds{1}), microsal::error_code::not_initialized, NULL);
    zassert_equal(work.close(), microsal::error_code::not_supported, NULL);
}

ZTEST_SUITE(osal_delayable_work, NULL, NULL, NULL, NULL, NULL);

// =========================================================================
// Object Wait Set
// =========================================================================

ZTEST(osal_object_wait_set, test_queue_readiness_returns_registered_id)
{
    microsal::object_wait_set         ws;
    microsal::queue<std::uint32_t, 4> q;
    zassert_true(q.valid(), NULL);
    zassert_true(ws.add(q, 17).ok(), NULL);
    zassert_true(q.send(99U).ok(), NULL);

    int         ready_ids[4]{};
    std::size_t n_ready = 0U;
    zassert_true(ws.wait(ready_ids, 4U, n_ready, microsal::milliseconds{200}).ok(), NULL);
    zassert_equal(n_ready, 1U, NULL);
    zassert_equal(ready_ids[0], 17, NULL);
}

ZTEST(osal_object_wait_set, test_notification_clear_on_exit)
{
    microsal::object_wait_set ws;
    microsal::notification<2> note;
    zassert_true(note.valid(), NULL);
    zassert_true(ws.add(note, 1U, 29, true).ok(), NULL);
    zassert_true(note.notify(0x55U, microsal::notification_action::overwrite, 1U).ok(), NULL);

    int         ready_ids[4]{};
    std::size_t n_ready = 0U;
    zassert_true(ws.wait(ready_ids, 4U, n_ready, microsal::milliseconds{200}).ok(), NULL);
    zassert_equal(n_ready, 1U, NULL);
    zassert_equal(ready_ids[0], 29, NULL);
    zassert_false(note.pending(1U), NULL);
}

ZTEST_SUITE(osal_object_wait_set, NULL, NULL, NULL, NULL, NULL);

// =========================================================================
// Memory Pool
// =========================================================================

ZTEST(osal_memory_pool, test_construction_and_alloc_free)
{
    microsal::memory_pool mp{z_pool_buf, sizeof(z_pool_buf), sizeof(std::uint32_t), 16U, "z_mp"};
    zassert_true(mp.valid(), "memory_pool construction should succeed");
    zassert_equal(mp.available(), 16U, NULL);

    void* blk = mp.allocate();
    zassert_not_null(blk, "allocate should return a block");
    zassert_equal(mp.available(), 15U, NULL);

    zassert_true(mp.deallocate(blk).ok(), "deallocate should succeed");
    zassert_equal(mp.available(), 16U, NULL);
}

ZTEST(osal_memory_pool, test_config_construction)
{
    const microsal::memory_pool_config cfg{z_pool_buf, sizeof(z_pool_buf), sizeof(std::uint32_t), 16U, "cfg_mp"};
    microsal::memory_pool              mp{cfg};
    zassert_true(mp.valid(), "config-constructed memory_pool should be valid");
    zassert_equal(mp.block_size(), sizeof(std::uint32_t), NULL);
}

ZTEST_SUITE(osal_memory_pool, NULL, NULL, NULL, NULL, NULL);

// =========================================================================
// Read-Write Lock
// =========================================================================

ZTEST(osal_rwlock, test_construction)
{
    microsal::rwlock rw;
    zassert_true(rw.valid(), "rwlock construction should succeed");
}

ZTEST(osal_rwlock, test_read_and_write_lock_unlock)
{
    microsal::rwlock rw;
    zassert_true(rw.valid(), NULL);

    zassert_true(rw.read_lock().ok(), "read_lock should succeed");
    zassert_true(rw.read_unlock().ok(), "read_unlock should succeed");

    zassert_true(rw.write_lock().ok(), "write_lock should succeed");
    zassert_true(rw.write_unlock().ok(), "write_unlock should succeed");
}

ZTEST_SUITE(osal_rwlock, NULL, NULL, NULL, NULL, NULL);

// =========================================================================
// Stream Buffer
// =========================================================================

ZTEST(osal_stream_buffer, test_construction)
{
    microsal::stream_buffer<64> sb;
    zassert_true(sb.valid(), "stream_buffer construction should succeed");
    zassert_equal(sb.available(), 0U, "fresh buffer should be empty");
    zassert_equal(sb.free_space(), 64U, "free_space should equal capacity");
}

ZTEST(osal_stream_buffer, test_send_receive)
{
    microsal::stream_buffer<64> sb;
    zassert_true(sb.valid(), NULL);

    const std::uint8_t tx[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    zassert_true(sb.try_send(tx, sizeof(tx)), "try_send should succeed");
    zassert_equal(sb.available(), 8U, "8 bytes should be available");
    zassert_equal(sb.free_space(), 56U, NULL);

    std::uint8_t rx[8]{};
    std::size_t  n = sb.try_receive(rx, sizeof(rx));
    zassert_equal(n, 8U, "try_receive should return 8 bytes");
    zassert_mem_equal(rx, tx, 8U, "received data mismatch");
    zassert_true(sb.empty(), "buffer should be empty after receive");
}

ZTEST(osal_stream_buffer, test_empty_receive_returns_zero)
{
    microsal::stream_buffer<32> sb;
    zassert_true(sb.valid(), NULL);
    std::uint8_t rx[8]{};
    zassert_equal(sb.try_receive(rx, sizeof(rx)), 0U, "empty buffer should return 0 bytes");
}

ZTEST(osal_stream_buffer, test_reset_clears_data)
{
    microsal::stream_buffer<32> sb;
    zassert_true(sb.valid(), NULL);
    const std::uint8_t data[4]{};
    zassert_true(sb.try_send(data, sizeof(data)), NULL);
    zassert_equal(sb.available(), 4U, NULL);
    zassert_true(sb.reset().ok(), "reset should succeed");
    zassert_equal(sb.available(), 0U, "buffer should be empty after reset");
}

ZTEST(osal_stream_buffer, test_send_isr_receive_isr)
{
    // send_isr / receive_isr are non-blocking.  On backends with
    // has_isr_stream_buffer == true they use the dedicated ISR API; on others
    // (including Zephyr) they fall back to the semaphore-based path.
    microsal::stream_buffer<64> sb;
    zassert_true(sb.valid(), NULL);

    const std::uint8_t tx[4] = {0x10U, 0x20U, 0x30U, 0x40U};
    zassert_true(sb.send_isr(tx, sizeof(tx)).ok(), "send_isr should succeed when space is available");
    zassert_equal(sb.available(), 4U, NULL);

    std::uint8_t rx[4]{};
    std::size_t  n = sb.receive_isr(rx, sizeof(rx));
    zassert_equal(n, 4U, "receive_isr should return 4 bytes");
    zassert_mem_equal(rx, tx, 4U, "received data mismatch");
    zassert_true(sb.empty(), "buffer should be empty after receive_isr");
}

ZTEST(osal_stream_buffer, test_receive_isr_empty_returns_zero)
{
    microsal::stream_buffer<32> sb;
    zassert_true(sb.valid(), NULL);
    std::uint8_t buf[8]{};
    zassert_equal(sb.receive_isr(buf, sizeof(buf)), 0U, "receive_isr on empty buffer must return 0");
}

ZTEST(osal_stream_buffer, test_trigger_level_below_threshold)
{
    // TriggerLevel=4: try_receive returns 0 while fewer than 4 bytes present.
    microsal::stream_buffer<64, 4U> sb;
    zassert_true(sb.valid(), NULL);

    const std::uint8_t three[3] = {1U, 2U, 3U};
    zassert_true(sb.try_send(three, sizeof(three)), NULL);
    zassert_equal(sb.available(), 3U, NULL);

    std::uint8_t rx[8]{};
    zassert_equal(sb.try_receive(rx, sizeof(rx)), 0U, "try_receive below TriggerLevel must return 0");
    zassert_equal(sb.available(), 3U, "data must remain pending");
}

ZTEST(osal_stream_buffer, test_trigger_level_at_threshold)
{
    // TriggerLevel=4: try_receive succeeds once 4 bytes are available.
    microsal::stream_buffer<64, 4U> sb;
    zassert_true(sb.valid(), NULL);

    const std::uint8_t four[4] = {0xAAU, 0xBBU, 0xCCU, 0xDDU};
    zassert_true(sb.try_send(four, sizeof(four)), NULL);

    std::uint8_t rx[8]{};
    std::size_t  n = sb.try_receive(rx, sizeof(rx));
    zassert_equal(n, 4U, "try_receive at TriggerLevel must return 4 bytes");
    zassert_equal(rx[0], 0xAAU, NULL);
    zassert_equal(rx[3], 0xDDU, NULL);
    zassert_true(sb.empty(), NULL);
}

ZTEST_SUITE(osal_stream_buffer, NULL, NULL, NULL, NULL, NULL);

// =========================================================================
// Message Buffer
// =========================================================================

ZTEST(osal_message_buffer, test_construction)
{
    microsal::message_buffer<64> mb;
    zassert_true(mb.valid(), "message_buffer construction should succeed");
    zassert_true(mb.empty(), "fresh message buffer should be empty");
}

ZTEST(osal_message_buffer, test_send_receive)
{
    microsal::message_buffer<64> mb;
    zassert_true(mb.valid(), NULL);

    const std::uint8_t msg[6] = {0x10, 0x20, 0x30, 0x40, 0x50, 0x60};
    zassert_true(mb.try_send(msg, sizeof(msg)), "try_send should succeed");
    zassert_equal(mb.next_message_size(), 6U, "next_message_size should equal payload length");

    std::uint8_t rx[16]{};
    std::size_t  n = mb.try_receive(rx, sizeof(rx));
    zassert_equal(n, 6U, "try_receive should return message length");
    zassert_mem_equal(rx, msg, 6U, "received message mismatch");
    zassert_true(mb.empty(), NULL);
}

ZTEST(osal_message_buffer, test_fifo_ordering)
{
    microsal::message_buffer<128> mb;
    zassert_true(mb.valid(), NULL);

    for (std::uint8_t i = 1U; i <= 3U; ++i)
    {
        zassert_true(mb.try_send(&i, 1U), "send %d failed", i);
    }
    for (std::uint8_t expected = 1U; expected <= 3U; ++expected)
    {
        std::uint8_t out = 0U;
        zassert_equal(mb.try_receive(&out, 1U), 1U, NULL);
        zassert_equal(out, expected, "FIFO order violated");
    }
}

ZTEST(osal_message_buffer, test_reset_clears_messages)
{
    microsal::message_buffer<64> mb;
    zassert_true(mb.valid(), NULL);
    const std::uint8_t msg[4] = {1, 2, 3, 4};
    zassert_true(mb.try_send(msg, sizeof(msg)), NULL);
    zassert_false(mb.empty(), NULL);
    zassert_true(mb.reset().ok(), "reset should succeed");
    zassert_true(mb.empty(), "buffer should be empty after reset");
}

ZTEST_SUITE(osal_message_buffer, NULL, NULL, NULL, NULL, NULL);

// =========================================================================
// C API (smoke test)
// =========================================================================

#include <microsal/osal_c.h>

ZTEST(osal_c_api, test_mutex_round_trip)
{
    osal_mutex_handle mtx{};
    zassert_equal(osal_c_mutex_create(&mtx, 0), OSAL_OK, NULL);
    zassert_equal(osal_c_mutex_lock(&mtx, OSAL_WAIT_FOREVER), OSAL_OK, NULL);
    zassert_equal(osal_c_mutex_unlock(&mtx), OSAL_OK, NULL);
    zassert_equal(osal_c_mutex_destroy(&mtx), OSAL_OK, NULL);
}

ZTEST(osal_c_api, test_semaphore_round_trip)
{
    osal_semaphore_handle sem{};
    zassert_equal(osal_c_semaphore_create(&sem, 1, 5), OSAL_OK, NULL);
    zassert_equal(osal_c_semaphore_take(&sem, OSAL_NO_WAIT), OSAL_OK, NULL);
    zassert_equal(osal_c_semaphore_give(&sem), OSAL_OK, NULL);
    osal_c_semaphore_destroy(&sem);
}

ZTEST(osal_c_api, test_create_with_cfg)
{
    const osal_mutex_config cfg = {0};
    osal_mutex_handle       mtx{};
    zassert_equal(osal_c_mutex_create_with_cfg(&mtx, &cfg), OSAL_OK, NULL);
    zassert_equal(osal_c_mutex_lock(&mtx, OSAL_WAIT_FOREVER), OSAL_OK, NULL);
    osal_c_mutex_unlock(&mtx);
    osal_c_mutex_destroy(&mtx);
}

ZTEST(osal_c_api, test_stream_buffer_round_trip)
{
    // Backing storage must be capacity+1 bytes (SPSC sentinel byte).
    static std::uint8_t       sbuf[33];
    osal_stream_buffer_handle sb{};
    zassert_equal(osal_c_stream_buffer_create(&sb, sbuf, 32, 1), OSAL_OK, NULL);

    const std::uint8_t tx[4] = {0xAA, 0xBB, 0xCC, 0xDD};
    zassert_equal(osal_c_stream_buffer_send(&sb, tx, sizeof(tx), OSAL_NO_WAIT), OSAL_OK, NULL);
    zassert_equal(osal_c_stream_buffer_available(&sb), 4U, NULL);

    std::uint8_t rx[4]{};
    zassert_equal(osal_c_stream_buffer_receive(&sb, rx, sizeof(rx), OSAL_NO_WAIT), 4U, NULL);
    zassert_mem_equal(rx, tx, 4U, "stream_buffer payload mismatch");
    osal_c_stream_buffer_destroy(&sb);
}

ZTEST(osal_c_api, test_message_buffer_round_trip)
{
    // Backing storage must be capacity+1 bytes.
    static std::uint8_t        mbuf[65];
    osal_message_buffer_handle mb{};
    zassert_equal(osal_c_message_buffer_create(&mb, mbuf, 64), OSAL_OK, NULL);

    const std::uint8_t msg[4] = {1, 2, 3, 4};
    zassert_equal(osal_c_message_buffer_send(&mb, msg, sizeof(msg), OSAL_NO_WAIT), OSAL_OK, NULL);
    zassert_equal(osal_c_message_buffer_available(&mb), 4U, "available should report payload size");

    std::uint8_t rx[4]{};
    zassert_equal(osal_c_message_buffer_receive(&mb, rx, sizeof(rx), OSAL_NO_WAIT), 4U, NULL);
    zassert_mem_equal(rx, msg, 4U, "message_buffer payload mismatch");
    osal_c_message_buffer_destroy(&mb);
}

ZTEST(osal_c_api, test_notification_round_trip)
{
    std::uint32_t            values[2]{};
    std::uint8_t             pending[2]{};
    osal_notification_handle note{};
    zassert_equal(osal_c_notification_create(&note, values, pending, 2U), OSAL_OK, NULL);
    zassert_equal(osal_c_notification_notify(&note, 0xBEEFU, OSAL_NOTIFICATION_OVERWRITE, 1U), OSAL_OK, NULL);
    zassert_equal(osal_c_notification_pending(&note, 1U), 1, NULL);

    std::uint32_t out = 0U;
    zassert_equal(osal_c_notification_wait(&note, 1U, &out, 0U, 0xFFFFFFFFU, OSAL_NO_WAIT), OSAL_OK, NULL);
    zassert_equal(out, 0xBEEFU, NULL);
    osal_c_notification_destroy(&note);
}

ZTEST(osal_c_api, test_delayable_work_round_trip)
{
    osal_work_queue_handle wq{};
    zassert_equal(osal_c_work_queue_create(&wq, z_wq_stack, K_THREAD_STACK_SIZEOF(z_wq_stack), 8U, "z_c_dw_wq"),
                  OSAL_OK, NULL);

    g_z_c_delayable_count = 0;
    osal_delayable_work_handle work{};
    if constexpr (!microsal::delayable_work::is_supported)
    {
        zassert_equal(osal_c_delayable_work_create(&work, &wq, zephyr_c_delayable_cb, &g_z_c_delayable_count, "z_c_dw"),
                      OSAL_NOT_SUPPORTED, "SMP must reject transient delayable work");
        osal_c_work_queue_destroy(&wq);
        return;
    }

    zassert_equal(osal_c_delayable_work_create(&work, &wq, zephyr_c_delayable_cb, &g_z_c_delayable_count, "z_c_dw"),
                  OSAL_OK, NULL);
    zassert_equal(osal_c_delayable_work_schedule(&work, 10U), OSAL_OK, NULL);
    zassert_equal(osal_c_delayable_work_flush(&work, microsal::clock_utils::ms_to_ticks(microsal::milliseconds{1000})),
                  OSAL_OK, NULL);
    zassert_equal(g_z_c_delayable_count, 1, NULL);
    zassert_equal(osal_c_delayable_work_destroy(&work), OSAL_OK, NULL);
    osal_c_work_queue_destroy(&wq);
}

ZTEST_SUITE(osal_c_api, NULL, NULL, NULL, NULL, NULL);

// =========================================================================
// Cross-thread integration: semaphore signalling between threads
// =========================================================================

static microsal::semaphore* g_xthread_sem;

static void xthread_child(void*)
{
    microsal::thread::sleep_for(microsal::milliseconds{20});
    g_xthread_sem->give();
}

ZTEST(osal_integration, test_cross_thread_semaphore)
{
    microsal::semaphore sem{microsal::semaphore_type::binary, 0U};
    zassert_true(sem.valid(), NULL);
    g_xthread_sem = &sem;

    microsal::thread        t;
    microsal::thread_config cfg{};
    cfg.entry       = xthread_child;
    cfg.arg         = nullptr;
    cfg.stack       = z_xthread_stack;
    cfg.stack_bytes = K_THREAD_STACK_SIZEOF(z_xthread_stack);
    cfg.name        = "z_xsem";
    zassert_true(t.create(cfg).ok(), NULL);

    // Should block until child gives (with generous timeout).
    zassert_true(sem.take_for(microsal::milliseconds{2000}), "cross-thread give/take");
    zassert_true(t.join().ok(), NULL);
}

// Cross-thread event flags
static microsal::event_flags* g_xthread_ef;

static void xthread_ef_setter(void*)
{
    microsal::thread::sleep_for(microsal::milliseconds{20});
    (void)g_xthread_ef->set(0x03);
}

ZTEST(osal_integration, test_cross_thread_event_flags)
{
    microsal::event_flags ef;
    zassert_true(ef.valid(), NULL);
    (void)ef.clear(0xFFFFFFFFU);
    g_xthread_ef = &ef;

    microsal::thread        t;
    microsal::thread_config cfg{};
    cfg.entry       = xthread_ef_setter;
    cfg.arg         = nullptr;
    cfg.stack       = z_xef_stack;
    cfg.stack_bytes = K_THREAD_STACK_SIZEOF(z_xef_stack);
    cfg.name        = "z_xef";
    zassert_true(t.create(cfg).ok(), NULL);

    microsal::event_bits_t actual = 0;
    auto                   r      = ef.wait_all(0x03, &actual, true, microsal::milliseconds{2000});
    zassert_true(r.ok(), "wait_all should succeed after child sets bits");
    zassert_equal(actual & 0x03, 0x03U, NULL);
    zassert_true(t.join().ok(), NULL);
}

// Cross-thread stream buffer: producer writes after a delay, consumer blocks.
static microsal::stream_buffer<64>* g_xthread_sb;

static void xthread_sb_producer(void*)
{
    microsal::thread::sleep_for(microsal::milliseconds{20});
    const std::uint8_t data[4] = {0x11, 0x22, 0x33, 0x44};
    (void)g_xthread_sb->send(data, sizeof(data));
}

ZTEST(osal_integration, test_cross_thread_stream_buffer)
{
    static microsal::stream_buffer<64> sb;
    zassert_true(sb.valid(), NULL);
    g_xthread_sb = &sb;

    microsal::thread        t;
    microsal::thread_config cfg{};
    cfg.entry       = xthread_sb_producer;
    cfg.arg         = nullptr;
    cfg.stack       = z_sb_stack;
    cfg.stack_bytes = K_THREAD_STACK_SIZEOF(z_sb_stack);
    cfg.name        = "z_sb_prod";
    zassert_true(t.create(cfg).ok(), NULL);

    std::uint8_t rx[4]{};
    std::size_t  n = sb.receive_for(rx, sizeof(rx), microsal::milliseconds{2000});
    zassert_equal(n, 4U, "cross-thread stream_buffer receive length mismatch");
    zassert_equal(rx[0], 0x11U, NULL);
    zassert_equal(rx[3], 0x44U, NULL);
    zassert_true(t.join().ok(), NULL);
}

// Cross-thread message buffer: producer sends a message after a delay.
static microsal::message_buffer<64>* g_xthread_mb;

static void xthread_mb_producer(void*)
{
    microsal::thread::sleep_for(microsal::milliseconds{20});
    const std::uint8_t msg[4] = {0xDE, 0xAD, 0xBE, 0xEF};
    (void)g_xthread_mb->send(msg, sizeof(msg));
}

ZTEST(osal_integration, test_cross_thread_message_buffer)
{
    static microsal::message_buffer<64> mb;
    zassert_true(mb.valid(), NULL);
    g_xthread_mb = &mb;

    microsal::thread        t;
    microsal::thread_config cfg{};
    cfg.entry       = xthread_mb_producer;
    cfg.arg         = nullptr;
    cfg.stack       = z_mb_stack;
    cfg.stack_bytes = K_THREAD_STACK_SIZEOF(z_mb_stack);
    cfg.name        = "z_mb_prod";
    zassert_true(t.create(cfg).ok(), NULL);

    std::uint8_t rx[4]{};
    std::size_t  n = mb.receive_for(rx, sizeof(rx), microsal::milliseconds{2000});
    zassert_equal(n, 4U, "cross-thread message_buffer receive length mismatch");
    zassert_equal(rx[0], 0xDEU, NULL);
    zassert_equal(rx[3], 0xEFU, NULL);
    zassert_true(t.join().ok(), NULL);
}

ZTEST_SUITE(osal_integration, NULL, NULL, NULL, NULL, NULL);

// =========================================================================
// Condvar — extended tests
// =========================================================================

static microsal::mutex*   g_cv_ext_mtx   = nullptr;
static microsal::condvar* g_cv_ext_cv    = nullptr;
static bool               g_cv_ext_ready = false;

static void cv_notifier_thread(void*)
{
    microsal::thread::sleep_for(microsal::milliseconds{20});
    {
        microsal::mutex::lock_guard lg{*g_cv_ext_mtx};
        g_cv_ext_ready = true;
    }
    g_cv_ext_cv->notify_one();
}

ZTEST(osal_condvar, test_wait_with_notify)
{
    microsal::mutex   m;
    microsal::condvar cv;
    zassert_true(m.valid(), NULL);
    zassert_true(cv.valid(), NULL);
    g_cv_ext_ready = false;
    g_cv_ext_mtx   = &m;
    g_cv_ext_cv    = &cv;

    microsal::thread        t;
    microsal::thread_config cfg{};
    cfg.entry       = cv_notifier_thread;
    cfg.arg         = nullptr;
    cfg.stack       = z_cv_wait_stack;
    cfg.stack_bytes = K_THREAD_STACK_SIZEOF(z_cv_wait_stack);
    cfg.name        = "z_cv_notify";
    zassert_true(t.create(cfg).ok(), NULL);

    {
        microsal::mutex::lock_guard lg{m};
        cv.wait(m, [] { return static_cast<bool>(g_cv_ext_ready); });
    }
    zassert_true(g_cv_ext_ready, "predicate-wait should have been satisfied");
    zassert_true(t.join().ok(), NULL);
}

ZTEST(osal_condvar, test_wait_for_timeout)
{
    microsal::mutex   m;
    microsal::condvar cv;
    zassert_true(m.valid(), NULL);
    zassert_true(cv.valid(), NULL);
    zassert_true(m.checked_lock().ok(), NULL);
    zassert_false(cv.wait_for(m, microsal::milliseconds{0}), NULL);
    zassert_true(m.checked_unlock().ok(), "poll must retain the mutex");
    zassert_true(m.checked_lock().ok(), NULL);
    bool signalled = cv.wait_for(m, microsal::milliseconds{30});
    zassert_true(m.checked_unlock().ok(), "expiry must restore mutex ownership");
    zassert_false(signalled, "wait_for should time out when nobody signals");

    // An extra recursive acquisition also permits the unlock above, but
    // leaves the mutex unavailable to a different thread.
    struct probe
    {
        microsal::mutex& mutex;
        bool             acquired{};
    } state{m};
    microsal::thread        worker;
    microsal::thread_config cfg{};
    cfg.stack       = z_cv_wait_stack;
    cfg.stack_bytes = K_THREAD_STACK_SIZEOF(z_cv_wait_stack);
    cfg.arg         = &state;
    cfg.entry       = [](void* arg)
    {
        auto&                               ctx = *static_cast<probe*>(arg);
        microsal::mutex::checked_lock_guard lock{ctx.mutex, microsal::milliseconds{0}};
        ctx.acquired = lock.owns_lock();
    };
    zassert_true(worker.create(cfg).ok(), NULL);
    zassert_true(worker.join().ok(), NULL);
    zassert_true(state.acquired, "expiry must restore exactly one lock level");
}

// =========================================================================
// RWLock — extended tests
// =========================================================================

static microsal::rwlock* g_rw_ext = nullptr;
static std::atomic<int>  g_rw_readers_inside{0};
static std::atomic_bool  g_rw_reader_saw_overlap{false};

static void rw_concurrent_reader(void*)
{
    (void)g_rw_ext->read_lock();
    g_rw_readers_inside.fetch_add(1, std::memory_order_relaxed);
    microsal::thread::sleep_for(microsal::milliseconds{40});
    if (g_rw_readers_inside.load(std::memory_order_relaxed) >= 2)
        g_rw_reader_saw_overlap.store(true, std::memory_order_relaxed);
    g_rw_readers_inside.fetch_sub(1, std::memory_order_relaxed);
    (void)g_rw_ext->read_unlock();
}

ZTEST(osal_rwlock, test_concurrent_readers)
{
    microsal::rwlock rw;
    zassert_true(rw.valid(), NULL);
    g_rw_ext = &rw;
    g_rw_readers_inside.store(0);
    g_rw_reader_saw_overlap.store(false, std::memory_order_relaxed);

    microsal::thread        ta, tb;
    microsal::thread_config ca{}, cb{};
    ca.entry       = rw_concurrent_reader;
    ca.stack       = z_rwlock_ra_stack;
    ca.stack_bytes = K_THREAD_STACK_SIZEOF(z_rwlock_ra_stack);
    ca.name        = "rw_ra";
    cb.entry       = rw_concurrent_reader;
    cb.stack       = z_rwlock_rb_stack;
    cb.stack_bytes = K_THREAD_STACK_SIZEOF(z_rwlock_rb_stack);
    cb.name        = "rw_rb";
    zassert_true(ta.create(ca).ok(), NULL);
    zassert_true(tb.create(cb).ok(), NULL);
    zassert_true(ta.join().ok(), NULL);
    zassert_true(tb.join().ok(), NULL);
    zassert_true(g_rw_reader_saw_overlap.load(std::memory_order_relaxed),
                 "two readers should hold read_lock concurrently");
}

ZTEST(osal_rwlock, test_write_lock_for_success)
{
    microsal::rwlock rw;
    zassert_true(rw.valid(), NULL);
    auto r = rw.write_lock_for(microsal::milliseconds{50});
    zassert_true(r.ok(), "write_lock_for on free rwlock should succeed");
    (void)rw.write_unlock();
}

ZTEST(osal_rwlock, test_read_guard_write_guard)
{
    microsal::rwlock rw;
    zassert_true(rw.valid(), NULL);
    {
        microsal::rwlock::read_guard rg{rw};
    }
    {
        microsal::rwlock::write_guard wg{rw};
    }
    // Both guards released — write_lock should succeed immediately.
    zassert_true(rw.write_lock().ok(), "rwlock should be free after guards destroyed");
    (void)rw.write_unlock();
}

// =========================================================================
// Ring buffer (header-only, no OS dependency)
// =========================================================================

ZTEST(osal_ring_buffer, test_empty_on_construction)
{
    microsal::ring_buffer<uint32_t, 8> rb;
    uint32_t                           val = 0;
    zassert_false(rb.full(), "fresh ring buffer should not be full");
    zassert_false(rb.try_pop(val), "pop on empty should return false");
}

ZTEST(osal_ring_buffer, test_push_pop)
{
    microsal::ring_buffer<uint32_t, 8> rb;
    zassert_true(rb.try_push(42U), "push should succeed on empty buffer");
    uint32_t val = 0;
    zassert_true(rb.try_pop(val), "pop after push should succeed");
    zassert_equal(val, 42U, "popped value should match");
}

ZTEST(osal_ring_buffer, test_fifo_ordering)
{
    microsal::ring_buffer<uint32_t, 8> rb;
    for (uint32_t i = 1U; i <= 3U; ++i)
        zassert_true(rb.try_push(i), NULL);
    for (uint32_t expected = 1U; expected <= 3U; ++expected)
    {
        uint32_t val = 0;
        zassert_true(rb.try_pop(val), NULL);
        zassert_equal(val, expected, "FIFO order violated");
    }
}

ZTEST(osal_ring_buffer, test_full_detection)
{
    microsal::ring_buffer<uint32_t, 4> rb;
    zassert_true(rb.try_push(1U), NULL);
    zassert_true(rb.try_push(2U), NULL);
    zassert_true(rb.try_push(3U), NULL);
    zassert_true(rb.try_push(4U), NULL);
    zassert_true(rb.full(), "should be full after 4/4 pushes");
    zassert_false(rb.try_push(5U), "push on full buffer should fail");
}

ZTEST(osal_ring_buffer, test_peek)
{
    microsal::ring_buffer<uint32_t, 8> rb;
    zassert_true(rb.try_push(99U), NULL);
    uint32_t peeked = 0, popped = 0;
    zassert_true(rb.peek(peeked), "peek should succeed");
    zassert_equal(peeked, 99U, "peek value should match");
    zassert_true(rb.try_pop(popped), NULL);
    zassert_equal(popped, 99U, "pop after peek should return same value");
    zassert_false(rb.try_pop(popped), "buffer should be empty after pop");
}

ZTEST(osal_ring_buffer, test_reset)
{
    microsal::ring_buffer<uint32_t, 4> rb;
    zassert_true(rb.try_push(1U), NULL);
    zassert_true(rb.try_push(2U), NULL);
    rb.reset();
    uint32_t val = 0;
    zassert_false(rb.try_pop(val), "buffer should be empty after reset");
}

ZTEST_SUITE(osal_ring_buffer, NULL, NULL, NULL, NULL, NULL);

// =========================================================================
// Thread-local data (header-only, C++ thread_local emulation)
// =========================================================================

static microsal::thread_local_data* g_tld_obj       = nullptr;
static int                          g_tld_child_val = 200;

static void tld_isolation_entry(void*)
{
    g_tld_obj->set(&g_tld_child_val);
    microsal::thread::sleep_for(microsal::milliseconds{20});
}

ZTEST(osal_thread_local_data, test_construction)
{
    microsal::thread_local_data tld;
    zassert_true(tld.valid(), "thread_local_data construction should succeed");
}

ZTEST(osal_thread_local_data, test_initial_nullptr)
{
    microsal::thread_local_data tld;
    zassert_is_null(tld.get(), "initial TLD value should be nullptr");
}

ZTEST(osal_thread_local_data, test_set_get)
{
    microsal::thread_local_data tld;
    int                         dummy = 42;
    tld.set(&dummy);
    zassert_equal_ptr(tld.get(), &dummy, "get should return the value that was set");
    tld.set(nullptr);
    zassert_is_null(tld.get(), "set(nullptr) should clear the value");
}

ZTEST(osal_thread_local_data, test_per_thread_isolation)
{
    microsal::thread_local_data tld;
    zassert_true(tld.valid(), NULL);
    int parent_val = 100;
    tld.set(&parent_val);
    g_tld_obj = &tld;

    microsal::thread        t;
    microsal::thread_config cfg{};
    cfg.entry       = tld_isolation_entry;
    cfg.arg         = nullptr;
    cfg.stack       = z_tld_stack;
    cfg.stack_bytes = K_THREAD_STACK_SIZEOF(z_tld_stack);
    cfg.name        = "z_tld_child";
    zassert_true(t.create(cfg).ok(), NULL);
    zassert_true(t.join().ok(), NULL);
    zassert_equal_ptr(tld.get(), &parent_val, "parent TLD should be unaffected by child set()");
    tld.set(nullptr);
}

ZTEST_SUITE(osal_thread_local_data, NULL, NULL, NULL, NULL, NULL);

// =========================================================================
// Spinlock (native on Zephyr)
// =========================================================================

ZTEST(osal_spinlock, test_construction)
{
    zassert_true(microsal::spinlock::is_supported, "spinlock should advertise native support on Zephyr");
    microsal::spinlock sl;
    zassert_true(sl.valid(), "spinlock construction should succeed");
}

ZTEST(osal_spinlock, test_lock_unlock_and_try_lock)
{
    microsal::spinlock sl;
    zassert_true(sl.valid(), NULL);
    zassert_true(sl.lock().ok(), "lock should succeed");
    sl.unlock();
    zassert_true(sl.try_lock(), "try_lock should succeed after unlock");
    sl.unlock();
}

ZTEST_SUITE(osal_spinlock, NULL, NULL, NULL, NULL, NULL);

// =========================================================================
// Barrier (shared emulation on Zephyr)
// =========================================================================

ZTEST(osal_barrier, test_count_one_returns_immediately)
{
    microsal::barrier barr{1U};
    zassert_true(barr.valid(), "barrier construction should succeed");
    const microsal::result r = barr.wait();
    zassert_true(r.ok() || (r == microsal::error_code::barrier_serial), "count-1 barrier should release immediately");
}

ZTEST(osal_barrier, test_two_thread_rendezvous)
{
    microsal::barrier barr{2U};
    std::atomic<int>  passed{0};
    struct ctx_t
    {
        microsal::barrier* barrier;
        std::atomic<int>*  passed;
    } ctx{&barr, &passed};

    zassert_true(barr.valid(), NULL);

    auto worker = [](void* arg)
    {
        auto*                  ctx = static_cast<ctx_t*>(arg);
        const microsal::result r   = ctx->barrier->wait();
        if (r.ok() || (r == microsal::error_code::barrier_serial))
        {
            ctx->passed->fetch_add(1);
        }
    };

    microsal::thread        ta;
    microsal::thread        tb;
    microsal::thread_config cfg{};
    cfg.entry       = worker;
    cfg.arg         = &ctx;
    cfg.stack       = z_barrier_a_stack;
    cfg.stack_bytes = K_THREAD_STACK_SIZEOF(z_barrier_a_stack);
    cfg.name        = "zbarr_a";
    zassert_true(ta.create(cfg).ok(), NULL);

    cfg.stack       = z_barrier_b_stack;
    cfg.stack_bytes = K_THREAD_STACK_SIZEOF(z_barrier_b_stack);
    cfg.name        = "zbarr_b";
    zassert_true(tb.create(cfg).ok(), NULL);

    zassert_true(ta.join().ok(), NULL);
    zassert_true(tb.join().ok(), NULL);
    zassert_equal(passed.load(), 2, "both threads should pass the barrier");
}

ZTEST_SUITE(osal_barrier, NULL, NULL, NULL, NULL, NULL);

// =========================================================================
// Wait set (native-only API unsupported on Zephyr)
// =========================================================================

ZTEST(osal_wait_set, test_construction_valid)
{
    zassert_false(microsal::wait_set::is_supported, "wait_set should report unsupported on Zephyr");
    microsal::wait_set ws;
    // has_wait_set == false → emulated mode → valid_ = true
    zassert_true(ws.valid(), "wait_set should be valid in emulated mode");
}

ZTEST(osal_wait_set, test_add_not_supported)
{
    microsal::wait_set ws;
    auto               r = ws.add(0, microsal::wait_events::readable);
    zassert_equal(static_cast<int>(r.code()), static_cast<int>(microsal::error_code::not_supported),
                  "add should return not_supported on Zephyr");
}

ZTEST(osal_wait_set, test_wait_not_supported)
{
    microsal::wait_set ws;
    int                ready_ids[4] = {};
    std::size_t        n            = 99U;
    auto               r            = ws.wait(ready_ids, 4U, n, microsal::milliseconds{10});
    zassert_equal(static_cast<int>(r.code()), static_cast<int>(microsal::error_code::not_supported),
                  "wait should return not_supported on Zephyr");
    zassert_equal(n, 0U, "n_ready should be 0 on not_supported");
}

ZTEST_SUITE(osal_wait_set, NULL, NULL, NULL, NULL, NULL);
