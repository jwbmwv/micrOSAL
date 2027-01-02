// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file main.cpp
/// @brief embOS backend checks on QEMU mps2-an385: waits, event flags, notifications and lifecycle.
/// @details Prints "FAIL: ..." for each failed check and exits through semihosting (QEMU exit 0 = pass).
#include "RTOS.h"
#include "semihost.h"

#include "../../task_notify_contract.hpp"

#include <microsal/microsal.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <limits>

namespace
{
unsigned checks   = 0U;
unsigned failures = 0U;

void check(bool condition, const char* description)
{
    ++checks;
    if (!condition)
    {
        ++failures;
        semihost_write("FAIL: ");
        semihost_write(description);
        semihost_write("\n");
    }
}

alignas(8) std::uint8_t runner_stack[16384];
alignas(8) std::uint8_t worker_stack[8192];
alignas(8) std::uint8_t raw_stack[2048];
alignas(8) std::uint8_t helper_stack[2048];

volatile std::uint32_t*        nvic_ipr0  = reinterpret_cast<volatile std::uint32_t*>(0xE000E400U);
volatile std::uint32_t*        nvic_iser0 = reinterpret_cast<volatile std::uint32_t*>(0xE000E100U);
volatile std::uint32_t*        nvic_ispr0 = reinterpret_cast<volatile std::uint32_t*>(0xE000E200U);
std::atomic<microsal::thread*> isr_target{nullptr};
std::atomic<microsal::active_traits::event_flags_handle_t*> isr_flags{nullptr};

struct simulated_timeout
{
    bool          active{false};
    std::uint32_t now{0xFFFF'FFF0U};
    std::uint64_t elapsed{0U};
    unsigned      calls{0U};

    void advance(OS_TIME ticks)
    {
        check(ticks > 0, "native timeout chunks remain positive");
        now += static_cast<std::uint32_t>(ticks);
        elapsed += static_cast<std::uint64_t>(ticks);
        ++calls;
    }
};
simulated_timeout simulated;
OS_EVENT*         clear_after_match = nullptr;

OS_TASKEVENT capture_match(OS_EVENT* event, OS_TASKEVENT got)
{
    if (event == clear_after_match && got != 0U)
    {
        clear_after_match = nullptr;
        OS_EVENT_ResetMask(event, got);
    }
    return got;
}

void pend_irq0() noexcept
{
    *nvic_ipr0  = 0xE0U;  // IRQ0 at the lowest priority, inside the embOS-managed range
    *nvic_iser0 = 1U;
    *nvic_ispr0 = 1U;
}
}  // namespace

extern "C"
{
    OS_I32       embos_real_ticks32(void) asm("__real_OS_TIME_GetTicks32");
    void         embos_real_delay(OS_TIME) asm("__real_OS_TASK_Delay");
    int          embos_real_mutex_wait(OS_MUTEX*, OS_TIME) asm("__real_OS_MUTEX_LockTimed");
    OS_BOOL      embos_real_semaphore_wait(OS_SEMAPHORE*, OS_TIME) asm("__real_OS_SEMAPHORE_TakeTimed");
    OS_TASKEVENT embos_real_event_get(OS_EVENT*, OS_TASKEVENT) asm("__real_OS_EVENT_GetMask");
    OS_TASKEVENT embos_real_event_wait(OS_EVENT*, OS_TASKEVENT, OS_TIME) asm("__real_OS_EVENT_GetMaskTimed");
    OS_TASKEVENT embos_real_event_block(OS_EVENT*, OS_TASKEVENT) asm("__real_OS_EVENT_GetMaskBlocked");
    OS_TASKEVENT embos_real_notify_wait(OS_TASKEVENT, OS_TIME) asm("__real_OS_TASKEVENT_GetSingleTimed");
    OS_I32       embos_wrap_ticks32(void) asm("__wrap_OS_TIME_GetTicks32");
    void         embos_wrap_delay(OS_TIME) asm("__wrap_OS_TASK_Delay");
    int          embos_wrap_mutex_wait(OS_MUTEX*, OS_TIME) asm("__wrap_OS_MUTEX_LockTimed");
    OS_BOOL      embos_wrap_semaphore_wait(OS_SEMAPHORE*, OS_TIME) asm("__wrap_OS_SEMAPHORE_TakeTimed");
    OS_TASKEVENT embos_wrap_event_get(OS_EVENT*, OS_TASKEVENT) asm("__wrap_OS_EVENT_GetMask");
    OS_TASKEVENT embos_wrap_event_wait(OS_EVENT*, OS_TASKEVENT, OS_TIME) asm("__wrap_OS_EVENT_GetMaskTimed");
    OS_TASKEVENT embos_wrap_event_block(OS_EVENT*, OS_TASKEVENT) asm("__wrap_OS_EVENT_GetMaskBlocked");
    OS_TASKEVENT embos_wrap_notify_wait(OS_TASKEVENT, OS_TIME) asm("__wrap_OS_TASKEVENT_GetSingleTimed");

    OS_I32 embos_wrap_ticks32(void)
    {
        return simulated.active ? static_cast<OS_I32>(simulated.now) : embos_real_ticks32();
    }

    void embos_wrap_delay(OS_TIME ticks)
    {
        if (simulated.active)
        {
            simulated.advance(ticks);
            return;
        }
        embos_real_delay(ticks);
    }

    int embos_wrap_mutex_wait(OS_MUTEX* mutex, OS_TIME ticks)
    {
        if (simulated.active)
        {
            simulated.advance(ticks);
            return 0;
        }
        return embos_real_mutex_wait(mutex, ticks);
    }

    OS_BOOL embos_wrap_semaphore_wait(OS_SEMAPHORE* sem, OS_TIME ticks)
    {
        if (simulated.active)
        {
            simulated.advance(ticks);
            return 0;
        }
        return embos_real_semaphore_wait(sem, ticks);
    }

    OS_TASKEVENT embos_wrap_event_get(OS_EVENT* event, OS_TASKEVENT mask)
    {
        return capture_match(event, embos_real_event_get(event, mask));
    }

    OS_TASKEVENT embos_wrap_event_wait(OS_EVENT* event, OS_TASKEVENT mask, OS_TIME ticks)
    {
        if (simulated.active)
        {
            simulated.advance(ticks);
            return 0U;
        }
        return capture_match(event, embos_real_event_wait(event, mask, ticks));
    }

    OS_TASKEVENT embos_wrap_event_block(OS_EVENT* event, OS_TASKEVENT mask)
    {
        return capture_match(event, embos_real_event_block(event, mask));
    }

    OS_TASKEVENT embos_wrap_notify_wait(OS_TASKEVENT mask, OS_TIME ticks)
    {
        if (simulated.active)
        {
            simulated.advance(ticks);
            return 0U;
        }
        return embos_real_notify_wait(mask, ticks);
    }
}

extern "C" void IRQ0_Handler(void)
{
    OS_INT_Enter();
    if (microsal::thread* t = isr_target.load(std::memory_order_acquire))
    {
        (void)t->notify_isr();
    }
    if (auto* flags = isr_flags.load(std::memory_order_acquire))
        (void)osal_event_flags_set_isr(flags, 2U);
    OS_INT_Leave();
}

namespace
{
void test_isr_notify()
{
    osal_test::notify_probe p;
    osal_test::run_notify_probe(
        check, p, worker_stack, sizeof(worker_stack), [](microsal::thread&) {},
        [](microsal::thread& t)
        {
            microsal::this_thread::sleep_for(microsal::milliseconds{50});
            isr_target.store(&t, std::memory_order_release);
            pend_irq0();
        });
    isr_target.store(nullptr, std::memory_order_release);
    check(p.rc[0] == microsal::error_code::ok && p.value[0] == 0U, "notify_isr() with value 0 wakes a blocked waiter");
}

// Application task events on an OSAL thread must neither wake a notification waiter nor be consumed by it.
constexpr OS_TASKEVENT app_event = 0x10U;

struct app_event_probe
{
    microsal::semaphore   ready{microsal::semaphore_type::binary, 0U};
    microsal::semaphore   done{microsal::semaphore_type::binary, 0U};
    std::atomic<OS_TASK*> self{nullptr};
    microsal::error_code  rc{microsal::error_code::not_initialized};
    std::uint32_t         value{0xFFFFFFFFU};
    OS_TASKEVENT          pending_after{0U};
    OS_TASKEVENT          consumed_after{0U};

    static void worker(void* arg)
    {
        auto* p = static_cast<app_event_probe*>(arg);
        p->self.store(OS_TASK_GetID(), std::memory_order_release);
        p->ready.give();
        p->rc             = microsal::thread::wait_for_notification(microsal::milliseconds{2000}, &p->value).code();
        p->pending_after  = OS_TASKEVENT_Get(OS_TASK_GetID());
        p->consumed_after = OS_TASKEVENT_GetSingleTimed(app_event, 1);
        p->done.give();
    }
};

void test_app_event_isolation()
{
    app_event_probe         p;
    microsal::thread        t;
    microsal::thread_config cfg{};
    cfg.entry       = app_event_probe::worker;
    cfg.arg         = &p;
    cfg.stack       = worker_stack;
    cfg.stack_bytes = sizeof(worker_stack);
    cfg.name        = "app_event";
    check(t.create(cfg).ok(), "app-event worker created");
    check(p.ready.take_for(microsal::milliseconds{2000}), "app-event worker started");
    microsal::this_thread::sleep_for(microsal::milliseconds{20});
    OS_TASKEVENT_Set(p.self.load(std::memory_order_acquire), app_event);
    check(!p.done.take_for(microsal::milliseconds{30}), "an application task event does not wake a notification wait");
    check(t.notify(7U).ok(), "notify(7) succeeds");
    check(p.done.take_for(microsal::milliseconds{2000}), "app-event worker finished");
    check(p.rc == microsal::error_code::ok && p.value == 7U, "notification value excludes application task events");
    check((p.pending_after & app_event) != 0U, "application task event is still pending after the notification");
    check(p.consumed_after == app_event, "application task event can still be consumed by the application");
    check(t.join().ok(), "app-event worker joined");
}

// Tasks not created by micrOSAL have no notification word.
OS_TASK              raw_task;
microsal::error_code raw_wait_rc{microsal::error_code::ok};
std::atomic<bool>    raw_done{false};

void raw_entry(void*)
{
    std::uint32_t v = 0U;
    raw_wait_rc     = osal_task_notify_wait(0U, 0U, &v, microsal::NO_WAIT).code();
    raw_done.store(true, std::memory_order_release);
    OS_TASK_Terminate(nullptr);
}

void test_foreign_task()
{
    OS_TASK_CreateEx(&raw_task, "raw", 50U, raw_entry, raw_stack, sizeof(raw_stack), 0U, nullptr);
    microsal::active_traits::thread_handle_t h{&raw_task};
    check(osal_task_notify(&h, 1U).code() == microsal::error_code::invalid_argument,
          "notify() to a task not created by micrOSAL is rejected");
    for (int i = 0; i < 100 && !raw_done.load(std::memory_order_acquire); ++i)
    {
        microsal::this_thread::sleep_for(microsal::milliseconds{1});
    }
    check(raw_done.load(std::memory_order_acquire), "foreign task ran");
    check(raw_wait_rc == microsal::error_code::not_supported,
          "wait from a task not created by micrOSAL is not supported");
}

// Thread lifecycle: entries may return, and join waits for that return.
struct lifecycle_probe
{
    microsal::semaphore release{microsal::semaphore_type::binary, 0U};
    std::atomic<bool>   finished{false};
    bool                block{false};

    static void worker(void* arg)
    {
        auto* p = static_cast<lifecycle_probe*>(arg);
        if (p->block)
        {
            (void)p->release.take_for(microsal::milliseconds{5000});
        }
        else
        {
            microsal::this_thread::sleep_for(microsal::milliseconds{20});
        }
        p->finished.store(true, std::memory_order_release);
    }
};

void start_lifecycle_worker(microsal::thread& t, lifecycle_probe& p)
{
    microsal::thread_config cfg{};
    cfg.entry       = lifecycle_probe::worker;
    cfg.arg         = &p;
    cfg.stack       = worker_stack;
    cfg.stack_bytes = sizeof(worker_stack);
    cfg.name        = "lifecycle";
    check(t.create(cfg).ok(), "lifecycle worker created");
}

void test_lifecycle()
{
    {
        lifecycle_probe  p;
        microsal::thread t;
        start_lifecycle_worker(t, p);
        check(t.join().ok(), "join() of a running thread succeeds");
        check(p.finished.load(std::memory_order_acquire), "join() waits until the entry function returns");
    }
    {
        lifecycle_probe  p;
        microsal::thread t;
        start_lifecycle_worker(t, p);
        microsal::this_thread::sleep_for(microsal::milliseconds{100});
        check(p.finished.load(std::memory_order_acquire), "an entry function may return before join()");
        check(t.join().ok(), "join() after the entry returned succeeds");
    }
    {
        lifecycle_probe p;
        p.block = true;
        microsal::thread t;
        start_lifecycle_worker(t, p);
        if constexpr (microsal::thread::supports_timed_join)
        {
            check(t.join_for(microsal::milliseconds{20}).code() == microsal::error_code::timeout,
                  "join_for() times out while the thread runs");
            check(t.valid() && !p.finished.load(std::memory_order_acquire),
                  "a timed-out join leaves the thread running");
        }
        p.release.give();
        check(t.join().ok() && p.finished.load(std::memory_order_acquire), "join() after release succeeds");
    }
    {
        // Slot reuse: every pool slot must come back after join().
        bool all_ok = true;
        for (int i = 0; i < 40; ++i)
        {
            lifecycle_probe         p;
            microsal::thread        t;
            microsal::thread_config cfg{};
            cfg.entry       = lifecycle_probe::worker;
            cfg.arg         = &p;
            cfg.stack       = worker_stack;
            cfg.stack_bytes = sizeof(worker_stack);
            all_ok          = all_ok && t.create(cfg).ok() && t.join().ok();
        }
        check(all_ok, "create/join cycles do not leak thread slots");
    }
}

// Forever waits must block and zero-timeout waits must poll (embOS: Take/Lock never block, *Blocked always do).
struct blocking_probe
{
    microsal::semaphore sem{microsal::semaphore_type::binary, 0U};
    microsal::mutex     mtx;
    microsal::semaphore owned{microsal::semaphore_type::binary, 0U};
    microsal::semaphore release{microsal::semaphore_type::binary, 0U};

    static void give_later(void* arg)
    {
        auto* p = static_cast<blocking_probe*>(arg);
        microsal::this_thread::sleep_for(microsal::milliseconds{30});
        p->sem.give();
    }

    static void hold_mutex(void* arg)
    {
        auto* p = static_cast<blocking_probe*>(arg);
        (void)p->mtx.checked_lock();
        p->owned.give();
        (void)p->release.take_for(microsal::milliseconds{5000});
        (void)p->mtx.checked_unlock();
    }
};

std::int64_t elapsed_ms(microsal::monotonic_clock::time_point since)
{
    return std::chrono::duration_cast<microsal::milliseconds>(microsal::monotonic_clock::now() - since).count();
}

void start_helper(microsal::thread& t, void (*entry)(void*), blocking_probe& p)
{
    microsal::thread_config cfg{};
    cfg.entry       = entry;
    cfg.arg         = &p;
    cfg.stack       = worker_stack;
    cfg.stack_bytes = sizeof(worker_stack);
    cfg.name        = "helper";
    check(t.create(cfg).ok(), "helper thread created");
}

void test_blocking_primitives()
{
    blocking_probe p;
    {
        microsal::thread t;
        start_helper(t, blocking_probe::give_later, p);
        const auto start = microsal::monotonic_clock::now();
        check(p.sem.checked_take().ok(), "semaphore take() succeeds once given");
        check(elapsed_ms(start) >= 20, "semaphore take() blocks until the semaphore is given");
        check(!p.sem.try_take(), "the single give was consumed by take()");
        check(t.join().ok(), "semaphore helper joined");
    }
    {
        const auto start = microsal::monotonic_clock::now();
        bool       any   = false;
        for (int i = 0; i < 20; ++i)
        {
            any = any || p.sem.try_take();
        }
        check(!any && elapsed_ms(start) < 5, "semaphore try_take() polls without waiting for a tick");
    }
    {
        microsal::thread t;
        start_helper(t, blocking_probe::hold_mutex, p);
        check(p.owned.take_for(microsal::milliseconds{2000}), "helper owns the mutex");
        const auto start = microsal::monotonic_clock::now();
        bool       any   = false;
        for (int i = 0; i < 20; ++i)
        {
            any = any || p.mtx.try_lock();
        }
        check(!any && elapsed_ms(start) < 5, "mutex try_lock() polls without waiting for a tick");
        microsal::this_thread::sleep_for(microsal::milliseconds{1});
        p.release.give();
        check(p.mtx.checked_lock().ok(), "mutex lock() succeeds once released");
        check(p.mtx.checked_unlock().ok(), "mutex unlock() by the owner succeeds");
        check(t.join().ok(), "mutex helper joined");
    }
    {
        microsal::thread t;
        start_helper(t, blocking_probe::hold_mutex, p);
        check(p.owned.take_for(microsal::milliseconds{2000}), "helper owns the mutex again");
        const auto              start = microsal::monotonic_clock::now();
        microsal::thread        releaser;
        microsal::thread_config cfg{};
        cfg.entry = [](void* arg)
        {
            microsal::this_thread::sleep_for(microsal::milliseconds{30});
            static_cast<blocking_probe*>(arg)->release.give();
        };
        cfg.arg         = &p;
        cfg.stack       = helper_stack;
        cfg.stack_bytes = sizeof(helper_stack);
        check(releaser.create(cfg).ok(), "releaser thread created");
        check(p.mtx.checked_lock().ok(), "mutex lock() succeeds after the owner unlocks");
        check(elapsed_ms(start) >= 20, "mutex lock() blocks while another thread owns the mutex");
        check(p.mtx.checked_unlock().ok(), "mutex unlock() after a blocking lock succeeds");
        check(t.join().ok() && releaser.join().ok(), "mutex helpers joined");
    }
}

void test_large_timeouts()
{
    constexpr microsal::tick_t requested      = microsal::WAIT_FOREVER - 1U;
    const auto                 verify_elapsed = []
    {
        simulated.active = false;
        check(simulated.elapsed == requested && simulated.calls > 1U,
              "finite waits retain the full duration across native timeout chunks and tick rollover");
    };
    microsal::active_traits::semaphore_handle_t sem{};
    check(osal_semaphore_create(&sem, 0U, 1U).ok(), "large-timeout semaphore created");
    simulated        = {};
    simulated.active = true;
    check(osal_semaphore_take(&sem, requested) == microsal::error_code::timeout, "large semaphore wait expires");
    verify_elapsed();
    check(osal_semaphore_destroy(&sem).ok(), "large-timeout semaphore destroyed");

    microsal::active_traits::mutex_handle_t mutex{};
    check(osal_mutex_create(&mutex, false).ok(), "large-timeout mutex created");
    simulated        = {};
    simulated.active = true;
    check(osal_mutex_lock(&mutex, requested) == microsal::error_code::timeout, "large mutex wait expires");
    verify_elapsed();
    check(osal_mutex_destroy(&mutex).ok(), "large-timeout mutex destroyed");

    lifecycle_probe p;
    p.block = true;
    microsal::thread t;
    start_lifecycle_worker(t, p);
    simulated        = {};
    simulated.active = true;
    check(t.join_for(microsal::milliseconds{requested}) == microsal::error_code::timeout, "large join wait expires");
    verify_elapsed();
    p.release.give();
    check(t.join().ok(), "a large timed-out join retains the live thread");

    microsal::active_traits::event_flags_handle_t event{};
    check(osal_event_flags_create(&event).ok(), "large-timeout event created");
    for (const bool all : {false, true})
    {
        simulated         = {};
        simulated.active  = true;
        const auto result = all ? osal_event_flags_wait_all(&event, 1U, nullptr, false, requested)
                                : osal_event_flags_wait_any(&event, 1U, nullptr, false, requested);
        check(result == microsal::error_code::timeout, "large event wait expires");
        verify_elapsed();
    }
    check(osal_event_flags_destroy(&event).ok(), "large-timeout event destroyed");

    simulated        = {};
    simulated.active = true;
    check(osal_task_notify_wait(0U, 0U, nullptr, requested) == microsal::error_code::timeout,
          "large notification wait expires");
    verify_elapsed();

    constexpr std::uint32_t sleep_ms    = 30U * 24U * 60U * 60U * 1000U;
    const OS_U64            sleep_ticks = OS_TIME_Convertms2Ticks(sleep_ms);
    simulated                           = {};
    simulated.active                    = true;
    osal_thread_sleep_ms(sleep_ms);
    simulated.active = false;
    check(simulated.elapsed == sleep_ticks && simulated.calls > 1U, "a 30-day sleep is not capped at OS_TIME::max()");
}

void test_event_flags()
{
    microsal::active_traits::event_flags_handle_t event{};
    if (!osal_event_flags_create(&event).ok())
    {
        check(false, "event-flags group created");
        return;
    }
    microsal::event_bits_t actual = 0U;
    check(osal_event_flags_wait_any(&event, 3U, &actual, false, microsal::NO_WAIT) == microsal::error_code::timeout,
          "empty wait_any polls without a match");
    check(osal_event_flags_wait_all(&event, 3U, &actual, false, microsal::NO_WAIT) == microsal::error_code::timeout,
          "empty wait_all polls without a match");
    check(osal_event_flags_set(&event, 5U).ok(), "initial and unrelated event bits set");
    check(osal_event_flags_wait_any(&event, 3U, &actual, false, microsal::NO_WAIT).ok() && actual == 1U,
          "polling wait_any returns only matched bits");
    const auto first_read  = osal_event_flags_get(&event);
    const auto second_read = osal_event_flags_get(&event);
    check(first_read == 5U && second_read == first_read, "manual-reset reads do not consume bits");
    check(osal_event_flags_wait_all(&event, 3U, &actual, false, microsal::NO_WAIT) == microsal::error_code::timeout,
          "wait_all requires every bit");
    check(osal_event_flags_clear(&event, 1U).ok(), "initial matched bit cleared selectively");

    for (const microsal::tick_t timeout : {microsal::tick_t{2000U}, microsal::WAIT_FOREVER})
    {
        microsal::thread        worker;
        microsal::thread_config cfg{};
        cfg.entry = [](void* arg)
        {
            auto* e = static_cast<microsal::active_traits::event_flags_handle_t*>(arg);
            microsal::this_thread::sleep_for(microsal::milliseconds{20});
            (void)osal_event_flags_set(e, 1U);
            microsal::this_thread::sleep_for(microsal::milliseconds{20});
            (void)osal_event_flags_set(e, 2U);
        };
        cfg.arg         = &event;
        cfg.stack       = worker_stack;
        cfg.stack_bytes = sizeof(worker_stack);
        check(worker.create(cfg).ok(), "event setter created");
        check(osal_event_flags_wait_any(&event, 3U, &actual, false, timeout).ok() && actual == 1U,
              "timed and forever wait_any return the first arriving bit");
        const auto start = microsal::monotonic_clock::now();
        check(osal_event_flags_wait_all(&event, 3U, &actual, false, timeout).ok() && actual == 3U,
              "wait_all handles separately arriving bits");
        check(elapsed_ms(start) >= 10, "wait_all blocks on missing bits instead of returning on a partial match");
        check(worker.join().ok(), "event setter joined");
        check(osal_event_flags_get(&event) == 7U, "successful non-clearing waits preserve all bits");
        check(osal_event_flags_clear(&event, 1U).ok() && osal_event_flags_get(&event) == 6U, "clear is selective");
        check(osal_event_flags_wait_all(&event, 2U, &actual, true, microsal::NO_WAIT).ok() && actual == 2U &&
                  osal_event_flags_get(&event) == 4U,
              "clear_on_exit clears only matched bits");
    }
    const auto start = microsal::monotonic_clock::now();
    check(osal_event_flags_wait_all(&event, 3U, nullptr, false, 20U) == microsal::error_code::timeout &&
              elapsed_ms(start) >= 15,
          "wait_all finite expiry honors its timeout when bits never arrive");

    // Inject a competing clear after the native matched snapshot, before the backend can return it.
    for (const bool all : {false, true})
    {
        for (const microsal::tick_t timeout : {microsal::NO_WAIT, microsal::tick_t{20U}, microsal::WAIT_FOREVER})
        {
            check(osal_event_flags_set(&event, 1U).ok(), "bit set for competing-clear check");
            clear_after_match = static_cast<OS_EVENT*>(event.native);
            actual            = 0U;
            const auto result = all ? osal_event_flags_wait_all(&event, 1U, &actual, false, timeout)
                                    : osal_event_flags_wait_any(&event, 1U, &actual, false, timeout);
            check(result.ok() && actual == 1U && clear_after_match == nullptr,
                  "successful waits retain the matched bits despite a competing clear");
            clear_after_match = nullptr;
            check(osal_event_flags_get(&event) == 4U, "the competing clear really removed the matched bit");
        }
    }
    check(osal_event_flags_destroy(&event).ok(), "event-flags group destroyed");
}

void test_wait_all_snapshots()
{
    microsal::active_traits::event_flags_handle_t event{};
    if (!osal_event_flags_create(&event).ok())
    {
        check(false, "wait_all snapshot group created");
        return;
    }
    struct probe
    {
        microsal::active_traits::event_flags_handle_t& event;
        microsal::event_bits_t                         initial;
        bool                                           from_isr;
        microsal::semaphore                            finished{microsal::semaphore_type::binary, 0U};
        bool                                           cleared{false};
        bool                                           rescued{false};
    };

    for (const auto initial : {0U, 1U})
        for (const microsal::tick_t timeout : {microsal::tick_t{100U}, microsal::WAIT_FOREVER})
        {
            probe                   p{event, initial, initial == 1U && timeout == microsal::WAIT_FOREVER};
            microsal::thread        setter;
            microsal::thread_config cfg{};
            cfg.entry = [](void* arg)
            {
                auto& ctx = *static_cast<probe*>(arg);
                // Let a competing waiter consume the newly posted bits before the runner resumes.
                OS_TASK_EnterRegion();
                const auto posted = 3U ^ ctx.initial;
                if (ctx.from_isr)
                {
                    isr_flags.store(&ctx.event, std::memory_order_release);
                    pend_irq0();
                    isr_flags.store(nullptr, std::memory_order_release);
                }
                else
                    (void)osal_event_flags_set(&ctx.event, posted);
                microsal::event_bits_t consumed{};
                ctx.cleared = osal_event_flags_wait_any(&ctx.event, posted, &consumed, true, microsal::NO_WAIT).ok() &&
                              consumed == posted;
                OS_TASK_LeaveRegion();
                // Bound a regression that blocks again after losing the first match.
                if (!ctx.finished.take_for(microsal::milliseconds{500}))
                {
                    ctx.rescued = true;
                    (void)osal_event_flags_set(&ctx.event, 3U);
                }
            };
            cfg.arg         = &p;
            cfg.stack       = worker_stack;
            cfg.stack_bytes = sizeof(worker_stack);
            cfg.priority    = microsal::PRIORITY_NORMAL;
            if (!setter.create(cfg).ok())
            {
                check(false, "wait_all snapshot setter created");
                break;
            }
            microsal::event_bits_t actual = 0U;
            check(osal_event_flags_get(&event) == 0U, "the lower-priority setter runs only once wait_all blocks");
            if (initial != 0U)
                check(osal_event_flags_set(&event, initial).ok(), "partial mask set before waiting");
            const auto result = osal_event_flags_wait_all(&event, 3U, &actual, false, timeout);
            p.finished.give();
            check(setter.join().ok(), "wait_all snapshot setter joined");
            check(result.ok() && actual == 3U && p.cleared && !p.rescued,
                  "wait_all preserves a full timed or forever native match across a competing clear");
            check(osal_event_flags_get(&event) == initial, "the competing clear removed only the newly posted bits");
            (void)osal_event_flags_clear(&event, 3U);
        }

    // The runner sees bit 1 before blocking, but the setter clears it before posting bit 2.
    check(osal_event_flags_set(&event, 1U).ok(), "first partial snapshot posted");
    microsal::thread        setter;
    microsal::thread_config cfg{};
    cfg.entry = [](void* arg)
    {
        auto* e = static_cast<microsal::active_traits::event_flags_handle_t*>(arg);
        (void)osal_event_flags_clear(e, 1U);
        (void)osal_event_flags_set(e, 2U);
    };
    cfg.arg         = &event;
    cfg.stack       = worker_stack;
    cfg.stack_bytes = sizeof(worker_stack);
    cfg.priority    = microsal::PRIORITY_NORMAL;
    check(setter.create(cfg).ok(), "partial snapshot setter created");
    check(osal_event_flags_wait_all(&event, 3U, nullptr, false, 50U) == microsal::error_code::timeout,
          "wait_all does not combine disjoint partial snapshots");
    check(setter.join().ok() && osal_event_flags_get(&event) == 2U, "only the second partial snapshot remains");
    check(osal_event_flags_destroy(&event).ok(), "wait_all snapshot group destroyed");
}

void runner(void*)
{
    test_blocking_primitives();
    test_event_flags();
    test_wait_all_snapshots();
    osal_test::verify_task_notify_contract(check, worker_stack, sizeof(worker_stack));
    test_isr_notify();
    test_app_event_isolation();
    test_foreign_task();
    test_lifecycle();
    test_large_timeouts();

    semihost_write("embOS harness: ");
    semihost_write_u32(checks - failures);
    semihost_write("/");
    semihost_write_u32(checks);
    semihost_write(" checks passed\n");
    semihost_exit(failures == 0U ? 1 : 0);
}

microsal::thread runner_thread;
}  // namespace

int main()
{
    OS_Init();
    OS_InitHW();
    microsal::thread_config cfg{};
    cfg.entry       = runner;
    cfg.priority    = static_cast<microsal::priority_t>(microsal::PRIORITY_HIGHEST - 10);
    cfg.stack       = runner_stack;
    cfg.stack_bytes = sizeof(runner_stack);
    cfg.name        = "runner";
    if (!runner_thread.create(cfg).ok())
    {
        semihost_write("FATAL: runner thread not created\n");
        semihost_exit(0);
    }
    OS_Start();
    return 0;
}
