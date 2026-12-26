// SPDX-License-Identifier: Apache-2.0
/// @file main.cpp
/// @brief embOS backend checks on QEMU mps2-an385: task notifications and thread lifecycle.
/// @details Prints "FAIL: ..." for each failed check and exits through semihosting (QEMU exit 0 = pass).
#include "RTOS.h"
#include "semihost.h"

#include "../../task_notify_contract.hpp"

#include <osal/osal.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>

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

volatile std::uint32_t*    nvic_ipr0  = reinterpret_cast<volatile std::uint32_t*>(0xE000E400U);
volatile std::uint32_t*    nvic_iser0 = reinterpret_cast<volatile std::uint32_t*>(0xE000E100U);
volatile std::uint32_t*    nvic_ispr0 = reinterpret_cast<volatile std::uint32_t*>(0xE000E200U);
std::atomic<osal::thread*> isr_target{nullptr};

void pend_irq0() noexcept
{
    *nvic_ipr0  = 0xE0U;  // IRQ0 at the lowest priority, inside the embOS-managed range
    *nvic_iser0 = 1U;
    *nvic_ispr0 = 1U;
}
}  // namespace

extern "C" void IRQ0_Handler(void)
{
    OS_INT_Enter();
    if (osal::thread* t = isr_target.load(std::memory_order_acquire))
    {
        (void)t->notify_isr();
    }
    OS_INT_Leave();
}

namespace
{
void test_isr_notify()
{
    osal_test::notify_probe p;
    osal_test::run_notify_probe(
        check, p, worker_stack, sizeof(worker_stack), [](osal::thread&) {},
        [](osal::thread& t)
        {
            osal::this_thread::sleep_for(osal::milliseconds{50});
            isr_target.store(&t, std::memory_order_release);
            pend_irq0();
        });
    isr_target.store(nullptr, std::memory_order_release);
    check(p.rc[0] == osal::error_code::ok && p.value[0] == 0U, "notify_isr() with value 0 wakes a blocked waiter");
}

// Application task events on an OSAL thread must neither wake a notification waiter nor be consumed by it.
constexpr OS_TASKEVENT app_event = 0x10U;

struct app_event_probe
{
    osal::semaphore       ready{osal::semaphore_type::binary, 0U};
    osal::semaphore       done{osal::semaphore_type::binary, 0U};
    std::atomic<OS_TASK*> self{nullptr};
    osal::error_code      rc{osal::error_code::not_initialized};
    std::uint32_t         value{0xFFFFFFFFU};
    OS_TASKEVENT          pending_after{0U};
    OS_TASKEVENT          consumed_after{0U};

    static void worker(void* arg)
    {
        auto* p = static_cast<app_event_probe*>(arg);
        p->self.store(OS_TASK_GetID(), std::memory_order_release);
        p->ready.give();
        p->rc             = osal::thread::wait_for_notification(osal::milliseconds{2000}, &p->value).code();
        p->pending_after  = OS_TASKEVENT_Get(OS_TASK_GetID());
        p->consumed_after = OS_TASKEVENT_GetSingleTimed(app_event, 1);
        p->done.give();
    }
};

void test_app_event_isolation()
{
    app_event_probe     p;
    osal::thread        t;
    osal::thread_config cfg{};
    cfg.entry       = app_event_probe::worker;
    cfg.arg         = &p;
    cfg.stack       = worker_stack;
    cfg.stack_bytes = sizeof(worker_stack);
    cfg.name        = "app_event";
    check(t.create(cfg).ok(), "app-event worker created");
    check(p.ready.take_for(osal::milliseconds{2000}), "app-event worker started");
    osal::this_thread::sleep_for(osal::milliseconds{20});
    OS_TASKEVENT_Set(p.self.load(std::memory_order_acquire), app_event);
    check(!p.done.take_for(osal::milliseconds{30}), "an application task event does not wake a notification wait");
    check(t.notify(7U).ok(), "notify(7) succeeds");
    check(p.done.take_for(osal::milliseconds{2000}), "app-event worker finished");
    check(p.rc == osal::error_code::ok && p.value == 7U, "notification value excludes application task events");
    check((p.pending_after & app_event) != 0U, "application task event is still pending after the notification");
    check(p.consumed_after == app_event, "application task event can still be consumed by the application");
    check(t.join().ok(), "app-event worker joined");
}

// Tasks not created by micrOSAL have no notification word.
OS_TASK           raw_task;
osal::error_code  raw_wait_rc{osal::error_code::ok};
std::atomic<bool> raw_done{false};

void raw_entry(void*)
{
    std::uint32_t v = 0U;
    raw_wait_rc     = osal_task_notify_wait(0U, 0U, &v, osal::NO_WAIT).code();
    raw_done.store(true, std::memory_order_release);
    OS_TASK_Terminate(nullptr);
}

void test_foreign_task()
{
    OS_TASK_CreateEx(&raw_task, "raw", 50U, raw_entry, raw_stack, sizeof(raw_stack), 0U, nullptr);
    osal::active_traits::thread_handle_t h{&raw_task};
    check(osal_task_notify(&h, 1U).code() == osal::error_code::invalid_argument,
          "notify() to a task not created by micrOSAL is rejected");
    for (int i = 0; i < 100 && !raw_done.load(std::memory_order_acquire); ++i)
    {
        osal::this_thread::sleep_for(osal::milliseconds{1});
    }
    check(raw_done.load(std::memory_order_acquire), "foreign task ran");
    check(raw_wait_rc == osal::error_code::not_supported, "wait from a task not created by micrOSAL is not supported");
}

// Thread lifecycle: entries may return, and join waits for that return.
struct lifecycle_probe
{
    osal::semaphore   release{osal::semaphore_type::binary, 0U};
    std::atomic<bool> finished{false};
    bool              block{false};

    static void worker(void* arg)
    {
        auto* p = static_cast<lifecycle_probe*>(arg);
        if (p->block)
        {
            (void)p->release.take_for(osal::milliseconds{5000});
        }
        else
        {
            osal::this_thread::sleep_for(osal::milliseconds{20});
        }
        p->finished.store(true, std::memory_order_release);
    }
};

void start_lifecycle_worker(osal::thread& t, lifecycle_probe& p)
{
    osal::thread_config cfg{};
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
        lifecycle_probe p;
        osal::thread    t;
        start_lifecycle_worker(t, p);
        check(t.join().ok(), "join() of a running thread succeeds");
        check(p.finished.load(std::memory_order_acquire), "join() waits until the entry function returns");
    }
    {
        lifecycle_probe p;
        osal::thread    t;
        start_lifecycle_worker(t, p);
        osal::this_thread::sleep_for(osal::milliseconds{100});
        check(p.finished.load(std::memory_order_acquire), "an entry function may return before join()");
        check(t.join().ok(), "join() after the entry returned succeeds");
    }
    {
        lifecycle_probe p;
        p.block = true;
        osal::thread t;
        start_lifecycle_worker(t, p);
        if constexpr (osal::thread::supports_timed_join)
        {
            check(t.join_for(osal::milliseconds{20}).code() == osal::error_code::timeout,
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
            lifecycle_probe     p;
            osal::thread        t;
            osal::thread_config cfg{};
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
    osal::semaphore sem{osal::semaphore_type::binary, 0U};
    osal::mutex     mtx;
    osal::semaphore owned{osal::semaphore_type::binary, 0U};
    osal::semaphore release{osal::semaphore_type::binary, 0U};

    static void give_later(void* arg)
    {
        auto* p = static_cast<blocking_probe*>(arg);
        osal::this_thread::sleep_for(osal::milliseconds{30});
        p->sem.give();
    }

    static void hold_mutex(void* arg)
    {
        auto* p = static_cast<blocking_probe*>(arg);
        (void)p->mtx.checked_lock();
        p->owned.give();
        (void)p->release.take_for(osal::milliseconds{5000});
        (void)p->mtx.checked_unlock();
    }
};

std::int64_t elapsed_ms(osal::monotonic_clock::time_point since)
{
    return std::chrono::duration_cast<osal::milliseconds>(osal::monotonic_clock::now() - since).count();
}

void start_helper(osal::thread& t, void (*entry)(void*), blocking_probe& p)
{
    osal::thread_config cfg{};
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
        osal::thread t;
        start_helper(t, blocking_probe::give_later, p);
        const auto start = osal::monotonic_clock::now();
        check(p.sem.checked_take().ok(), "semaphore take() succeeds once given");
        check(elapsed_ms(start) >= 20, "semaphore take() blocks until the semaphore is given");
        check(!p.sem.try_take(), "the single give was consumed by take()");
        check(t.join().ok(), "semaphore helper joined");
    }
    {
        const auto start = osal::monotonic_clock::now();
        bool       any   = false;
        for (int i = 0; i < 20; ++i)
        {
            any = any || p.sem.try_take();
        }
        check(!any && elapsed_ms(start) < 5, "semaphore try_take() polls without waiting for a tick");
    }
    {
        osal::thread t;
        start_helper(t, blocking_probe::hold_mutex, p);
        check(p.owned.take_for(osal::milliseconds{2000}), "helper owns the mutex");
        const auto start = osal::monotonic_clock::now();
        bool       any   = false;
        for (int i = 0; i < 20; ++i)
        {
            any = any || p.mtx.try_lock();
        }
        check(!any && elapsed_ms(start) < 5, "mutex try_lock() polls without waiting for a tick");
        osal::this_thread::sleep_for(osal::milliseconds{1});
        p.release.give();
        check(p.mtx.checked_lock().ok(), "mutex lock() succeeds once released");
        check(p.mtx.checked_unlock().ok(), "mutex unlock() by the owner succeeds");
        check(t.join().ok(), "mutex helper joined");
    }
    {
        osal::thread t;
        start_helper(t, blocking_probe::hold_mutex, p);
        check(p.owned.take_for(osal::milliseconds{2000}), "helper owns the mutex again");
        const auto          start = osal::monotonic_clock::now();
        osal::thread        releaser;
        osal::thread_config cfg{};
        cfg.entry = [](void* arg)
        {
            osal::this_thread::sleep_for(osal::milliseconds{30});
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

void runner(void*)
{
    test_blocking_primitives();
    osal_test::verify_task_notify_contract(check, worker_stack, sizeof(worker_stack));
    test_isr_notify();
    test_app_event_isolation();
    test_foreign_task();
    test_lifecycle();

    semihost_write("embOS harness: ");
    semihost_write_u32(checks - failures);
    semihost_write("/");
    semihost_write_u32(checks);
    semihost_write(" checks passed\n");
    semihost_exit(failures == 0U ? 1 : 0);
}

osal::thread runner_thread;
}  // namespace

int main()
{
    OS_Init();
    OS_InitHW();
    osal::thread_config cfg{};
    cfg.entry       = runner;
    cfg.priority    = static_cast<osal::priority_t>(osal::PRIORITY_HIGHEST - 10);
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
