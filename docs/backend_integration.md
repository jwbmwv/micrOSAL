# MicrOSAL — Backend Integration Guide

## Zephyr Version Policy

The Zephyr CI baselines are **v3.7.0 LTS** with SDK **0.16.8** and
**v4.5.0** with SDK **1.0.1**, on both `native_sim` and
`nrf52840dk/nrf52840` via Renode. The advisory Twister discovery sweep
uses v4.5.0. Zephyr v4.5 requires CMake **3.28+** and Python **3.12+**.

Keep the C++20 Kconfig fragment enabled and use
`k_work_queue_thread_get()` rather than the work queue's deprecated `thread`
member; the accessor is available in both tested release lines.
Hardware-cycle conversion helpers use the same
`CONFIG_TIMER_HAS_64BIT_CYCLE_COUNTER` guard as their callers, avoiding
unused-function warnings when that capability is disabled.
Twister tags must be YAML lists (`tags: [osal, rtos, abstraction]`), not
space-separated strings; the list form also works with v3.7.
Use a separate west workspace for each release, with MicrOSAL supplied through
`EXTRA_ZEPHYR_MODULES`. See [Test Coverage](TestCoverage.md)
for commands and the distinction between local results, configured CI lanes,
simulation, and hardware validation.

## Adding a New Backend

Follow these steps to integrate a new RTOS or platform.

For an existing reproducible SDK-backed example, see
`tests/threadx/CMakeLists.txt`. It pins the
ThreadX kernel commit, compiles the actual adapter and C bridge, links the
upstream Linux/GNU port, and runs focused runtime checks. Reproduction commands
and evidence limits are in [Test Coverage](TestCoverage.md).
Keep SDK compilation, simulator execution, hosted-profile emulation, and
hardware sign-off distinct when reporting backend support.

---

### Step 1 — Add a backend tag and selector

Add the new backend tag in `include/microsal/capabilities.hpp` alongside the
existing `backend_*` forward declarations:

```cpp
struct backend_mynewrtos {};
```

Then update `include/microsal/backends.hpp` so the selector logic recognizes the
new macro in all three places it is validated:

- `detail::backend_selection_flags`
- the "define exactly one `OSAL_BACKEND_*` macro" validation block
- the `active_backend` `#elif` chain

The alias block should gain:

```cpp
#elif defined(OSAL_BACKEND_MYNEWRTOS)
using active_backend = backend_mynewrtos;
```

Finally, extend `backend_tag` in `include/microsal/concepts.hpp` so the compile-time
concept checks accept the new tag.

---

### Step 2 — Define capability flags

In `include/microsal/capabilities.hpp`, add a specialisation:

```cpp
template<>
struct capabilities<backend_mynewrtos> {
    static constexpr bool has_recursive_mutex       = true;
    static constexpr bool has_timed_mutex           = true;
    static constexpr bool has_priority_inheritance  = true;   // set false if no PI on mutexes
    static constexpr bool has_isr_semaphore         = true;
    static constexpr bool has_timed_semaphore       = true;
    static constexpr bool has_thread_affinity       = false;
    static constexpr bool has_timed_join            = false;
    static constexpr bool has_thread_suspend_resume = false;
    static constexpr bool has_thread_local_data     = true;   // header-only emulation
    static constexpr bool has_dynamic_thread_priority = true; // runtime priority change API
    static constexpr bool has_task_notification     = false;  // direct-to-task lightweight signal
    static constexpr bool has_stack_overflow_detection = false;
    static constexpr bool has_cpu_load_stats        = false;
    static constexpr bool has_isr_queue             = true;
    static constexpr bool has_timed_queue           = true;
    static constexpr bool has_timer                 = true;
    static constexpr bool has_periodic_timer        = true;
    static constexpr bool timer_callbacks_may_run_in_isr = false;
    static constexpr bool has_native_event_flags    = false;
    static constexpr bool has_isr_event_flags       = false;
    static constexpr bool has_timed_event_flags     = true;
    static constexpr bool has_wait_set              = false;  // native-only; use object_wait_set for portable OSAL-object waiting
    static constexpr bool has_native_work_queue     = false;
    static constexpr bool has_isr_work_queue_submit = false;
    static constexpr bool has_native_condvar        = false;
    static constexpr bool has_native_memory_pool    = false;
    static constexpr bool has_native_stream_buffer  = false;
    static constexpr bool has_isr_stream_buffer     = false;
    static constexpr bool has_native_message_buffer = false;  // length-prefixed message buffers
    static constexpr bool has_isr_message_buffer    = false;
    static constexpr bool has_native_rwlock         = false;
    static constexpr bool has_spinlock              = false;  // native-only; prefer mutex when false
    static constexpr bool has_barrier               = true;   // prefer shared barrier emulation when mutex + condvar + threads are available
    static constexpr bool has_monotonic_clock       = true;
    static constexpr bool has_system_clock          = false;
    static constexpr bool has_high_resolution       = false;
};
```

Set only the flags that your RTOS natively supports. If software timers can
invoke callbacks from ISR context, set `timer_callbacks_may_run_in_isr = true`;
portable `delayable_work` relies on `has_isr_work_queue_submit` to decide
whether that backend can safely hand timer expiry over to a work queue.

Flags that are `false` keep the wrapper on its unsupported runtime path and let
application code skip the feature with `if constexpr`.  For code that must fail
the build instead of accepting the runtime `error_code::not_supported` path,
MicrOSAL also exposes opt-in compile-time requirement helpers such as
`microsal::spinlock::require_support()`, `microsal::wait_set::require_support()`, and
`microsal::thread::require_task_notification_support()`.

Whenever a feature can be satisfied by a shared MicrOSAL emulation, prefer
advertising it as supported.  `microsal::barrier` is the clearest example: most
backends should set `has_barrier = true` and include the shared barrier layer
rather than leaving it as a stub.

`has_thread_local_data` should be `true` in MicrOSAL backends because the
portable header-only emulation (`microsal::thread_local_data`) is part of the
baseline C++20 implementation.

On POSIX-compatible backends (POSIX, Linux, NuttX, QNX, RTEMS, INTEGRITY), define
`OSAL_THREAD_LOCAL_USE_NATIVE=1` to use pthread TLS instead of the C++
`thread_local` emulation. This is opt-in because key lifecycle semantics may
differ slightly from the default emulation contract.

For FreeRTOS, the same switch uses task-local storage slots when
`configNUM_THREAD_LOCAL_STORAGE_POINTERS > 0`. Zephyr keeps emulation mode
because `k_thread_custom_data` is a single-slot API incompatible with
micrOSAL's keyed multi-slot contract.

You can check backend-native TLS availability via:

`microsal::has_native_thread_local_data<backend_tag>`

---

### Step 3 — Define handle types

In `include/microsal/backend_traits.hpp`, add a specialisation for your backend:

```cpp
template<>
struct backend_traits<backend_mynewrtos> {
    static constexpr std::size_t default_stack_bytes     = 2048U;
    static constexpr std::size_t thread_storage_bytes    = 256U;
    static constexpr std::size_t mutex_storage_bytes     = 64U;
    static constexpr std::size_t semaphore_storage_bytes = 64U;
    static constexpr std::size_t queue_storage_bytes     = 128U;
    static constexpr std::size_t timer_storage_bytes     = 64U;
    static constexpr std::size_t event_flags_storage_bytes = 64U;
    static constexpr std::size_t wait_set_storage_bytes  = 0U;

    struct thread_handle_t       { void* native; };
    struct mutex_handle_t        { void* native; };
    struct semaphore_handle_t    { void* native; };
    struct queue_handle_t        { void* native; };
    struct timer_handle_t        { void* native; };
    struct event_flags_handle_t  { void* native; };
    struct wait_set_handle_t     { void* native; };
    struct work_queue_handle_t   { void* native; };
    struct condvar_handle_t      { void* native; };
    struct memory_pool_handle_t  { void* native; };
    struct stream_buffer_handle_t  { void* native; };
    struct message_buffer_handle_t { void* native; };
    struct rwlock_handle_t       { void* native; };
};
```

For bare-metal backends, replace `void* native` with a concrete struct:

```cpp
struct mutex_handle_t {
    volatile std::uint32_t lock_word;
    bool                   valid;
};
```

---

### Step 4 — Implement the C-linkage functions

Create `src/mynewrtos/mynewrtos_backend.cpp`:

```cpp
#define OSAL_BACKEND_MYNEWRTOS
#include <microsal/microsal.hpp>
#include <mynewrtos.h>

extern "C" {

// ---- Clock ---------------------------------------------------------------
std::int64_t      osal_clock_monotonic_ms() noexcept;
std::int64_t      osal_clock_system_ms()    noexcept;
microsal::tick_t      osal_clock_ticks()        noexcept;
std::uint32_t     osal_clock_tick_period_us() noexcept;

// ---- Thread --------------------------------------------------------------
microsal::result osal_thread_create(
    microsal::active_traits::thread_handle_t*,
    void(*)(void*), void*, microsal::priority_t,
    microsal::affinity_t, void*, microsal::stack_size_t, const char*) noexcept;
microsal::result osal_thread_join(microsal::active_traits::thread_handle_t*, microsal::tick_t) noexcept;
microsal::result osal_thread_detach(microsal::active_traits::thread_handle_t*) noexcept;
microsal::result osal_thread_set_priority(microsal::active_traits::thread_handle_t*, microsal::priority_t) noexcept;
microsal::result osal_thread_set_affinity(microsal::active_traits::thread_handle_t*, microsal::affinity_t) noexcept;
void         osal_thread_yield() noexcept;
void         osal_thread_sleep_ms(std::uint32_t) noexcept;

// ---- Mutex ---------------------------------------------------------------
microsal::result osal_mutex_create(microsal::active_traits::mutex_handle_t*, bool recursive) noexcept;
microsal::result osal_mutex_destroy(microsal::active_traits::mutex_handle_t*) noexcept;
microsal::result osal_mutex_lock(microsal::active_traits::mutex_handle_t*, microsal::tick_t) noexcept;
microsal::result osal_mutex_try_lock(microsal::active_traits::mutex_handle_t*) noexcept;
microsal::result osal_mutex_unlock(microsal::active_traits::mutex_handle_t*) noexcept;

// ---- Semaphore -----------------------------------------------------------
microsal::result osal_semaphore_create(microsal::active_traits::semaphore_handle_t*, unsigned init, unsigned max) noexcept;
microsal::result osal_semaphore_destroy(microsal::active_traits::semaphore_handle_t*) noexcept;
microsal::result osal_semaphore_give(microsal::active_traits::semaphore_handle_t*) noexcept;
microsal::result osal_semaphore_give_isr(microsal::active_traits::semaphore_handle_t*) noexcept;
microsal::result osal_semaphore_take(microsal::active_traits::semaphore_handle_t*, microsal::tick_t) noexcept;
microsal::result osal_semaphore_try_take(microsal::active_traits::semaphore_handle_t*) noexcept;

// ---- Queue ---------------------------------------------------------------
microsal::result osal_queue_create(microsal::active_traits::queue_handle_t*, void*, std::size_t item_sz, std::size_t cap) noexcept;
microsal::result osal_queue_destroy(microsal::active_traits::queue_handle_t*) noexcept;
microsal::result osal_queue_send(microsal::active_traits::queue_handle_t*, const void*, microsal::tick_t) noexcept;
microsal::result osal_queue_send_isr(microsal::active_traits::queue_handle_t*, const void*) noexcept;
microsal::result osal_queue_receive(microsal::active_traits::queue_handle_t*, void*, microsal::tick_t) noexcept;
microsal::result osal_queue_receive_isr(microsal::active_traits::queue_handle_t*, void*) noexcept;
microsal::result osal_queue_peek(microsal::active_traits::queue_handle_t*, void*, microsal::tick_t) noexcept;
std::size_t  osal_queue_count(const microsal::active_traits::queue_handle_t*) noexcept;
std::size_t  osal_queue_free(const microsal::active_traits::queue_handle_t*) noexcept;
```

> **Mailbox note** — There is intentionally no separate mailbox backend ABI.
> `microsal::mailbox<T>` is a header-only `microsal::queue<T, 1>` adapter; a backend that
> implements queue `create/send/receive/peek/count/free` automatically supports
> mailbox as well.  If the RTOS already has a native mailbox primitive, mapping
> the queue depth-1 case onto that primitive is fine and keeps the public API
> unchanged.

```cpp
// ---- Timer ---------------------------------------------------------------
microsal::result osal_timer_create(microsal::active_traits::timer_handle_t*, const char*,
    osal_timer_callback_t, void*, microsal::tick_t period, bool auto_reload) noexcept;
microsal::result osal_timer_destroy(microsal::active_traits::timer_handle_t*) noexcept;
microsal::result osal_timer_start(microsal::active_traits::timer_handle_t*) noexcept;
microsal::result osal_timer_stop(microsal::active_traits::timer_handle_t*) noexcept;
microsal::result osal_timer_reset(microsal::active_traits::timer_handle_t*) noexcept;
microsal::result osal_timer_set_period(microsal::active_traits::timer_handle_t*, microsal::tick_t) noexcept;
bool         osal_timer_is_active(const microsal::active_traits::timer_handle_t*) noexcept;

// ---- Event flags ---------------------------------------------------------
microsal::result      osal_event_flags_create(microsal::active_traits::event_flags_handle_t*) noexcept;
microsal::result      osal_event_flags_destroy(microsal::active_traits::event_flags_handle_t*) noexcept;
microsal::result      osal_event_flags_set(microsal::active_traits::event_flags_handle_t*, microsal::event_bits_t) noexcept;
microsal::result      osal_event_flags_clear(microsal::active_traits::event_flags_handle_t*, microsal::event_bits_t) noexcept;
microsal::event_bits_t osal_event_flags_get(const microsal::active_traits::event_flags_handle_t*) noexcept;
microsal::result      osal_event_flags_wait_any(microsal::active_traits::event_flags_handle_t*,
    microsal::event_bits_t, microsal::event_bits_t*, bool clear_on_exit, microsal::tick_t) noexcept;
microsal::result      osal_event_flags_wait_all(microsal::active_traits::event_flags_handle_t*,
    microsal::event_bits_t, microsal::event_bits_t*, bool clear_on_exit, microsal::tick_t) noexcept;
microsal::result      osal_event_flags_set_isr(microsal::active_traits::event_flags_handle_t*, microsal::event_bits_t) noexcept;

// ---- Wait-set (stub if not supported) ------------------------------------
microsal::result osal_wait_set_create(microsal::active_traits::wait_set_handle_t*) noexcept;
microsal::result osal_wait_set_destroy(microsal::active_traits::wait_set_handle_t*) noexcept;
microsal::result osal_wait_set_add(microsal::active_traits::wait_set_handle_t*, int fd, std::uint32_t events) noexcept;
microsal::result osal_wait_set_remove(microsal::active_traits::wait_set_handle_t*, int fd) noexcept;
microsal::result osal_wait_set_wait(microsal::active_traits::wait_set_handle_t*,
    int* fds_ready, std::size_t max_ready, std::size_t* n_ready, microsal::tick_t) noexcept;

// ---- Work queue ----------------------------------------------------------
microsal::result osal_work_queue_create(microsal::active_traits::work_queue_handle_t*,
    void* stack, std::size_t stack_bytes, std::size_t depth, const char* name) noexcept;
microsal::result osal_work_queue_destroy(microsal::active_traits::work_queue_handle_t*) noexcept;
microsal::result osal_work_queue_submit(microsal::active_traits::work_queue_handle_t*,
    osal_work_func_t func, void* arg) noexcept;
microsal::result osal_work_queue_submit_from_isr(microsal::active_traits::work_queue_handle_t*,
    osal_work_func_t func, void* arg) noexcept;
microsal::result osal_work_queue_flush(microsal::active_traits::work_queue_handle_t*, microsal::tick_t timeout) noexcept;
microsal::result osal_work_queue_cancel_all(microsal::active_traits::work_queue_handle_t*) noexcept;
std::size_t  osal_work_queue_pending(const microsal::active_traits::work_queue_handle_t*) noexcept;

// ---- Condition variable --------------------------------------------------
microsal::result osal_condvar_create(microsal::active_traits::condvar_handle_t*) noexcept;
microsal::result osal_condvar_destroy(microsal::active_traits::condvar_handle_t*) noexcept;
microsal::result osal_condvar_wait(microsal::active_traits::condvar_handle_t*,
    microsal::active_traits::mutex_handle_t*) noexcept;
microsal::result osal_condvar_notify_one(microsal::active_traits::condvar_handle_t*) noexcept;
microsal::result osal_condvar_notify_all(microsal::active_traits::condvar_handle_t*) noexcept;

// ---- Memory pool ---------------------------------------------------------
microsal::result osal_memory_pool_create(microsal::active_traits::memory_pool_handle_t*,
    void* buffer, std::size_t buf_bytes, std::size_t block_size,
    std::size_t block_count, const char* name) noexcept;
microsal::result osal_memory_pool_destroy(microsal::active_traits::memory_pool_handle_t*) noexcept;
void*        osal_memory_pool_allocate(microsal::active_traits::memory_pool_handle_t*) noexcept;
void*        osal_memory_pool_allocate_timed(microsal::active_traits::memory_pool_handle_t*,
    microsal::tick_t timeout) noexcept;
microsal::result osal_memory_pool_deallocate(microsal::active_traits::memory_pool_handle_t*,
    void* block) noexcept;
std::size_t  osal_memory_pool_available(const microsal::active_traits::memory_pool_handle_t*) noexcept;

// ---- Read-write lock -----------------------------------------------------
microsal::result osal_rwlock_create(microsal::active_traits::rwlock_handle_t*) noexcept;
microsal::result osal_rwlock_destroy(microsal::active_traits::rwlock_handle_t*) noexcept;
microsal::result osal_rwlock_read_lock(microsal::active_traits::rwlock_handle_t*,
    microsal::tick_t timeout) noexcept;
microsal::result osal_rwlock_read_unlock(microsal::active_traits::rwlock_handle_t*) noexcept;
microsal::result osal_rwlock_write_lock(microsal::active_traits::rwlock_handle_t*,
    microsal::tick_t timeout) noexcept;
microsal::result osal_rwlock_write_unlock(microsal::active_traits::rwlock_handle_t*) noexcept;

// ---- Stream buffer -------------------------------------------------------
microsal::result osal_stream_buffer_create(microsal::active_traits::stream_buffer_handle_t*,
    void* buffer, std::size_t capacity, std::size_t trigger_level) noexcept;
microsal::result osal_stream_buffer_destroy(microsal::active_traits::stream_buffer_handle_t*) noexcept;
microsal::result osal_stream_buffer_send(microsal::active_traits::stream_buffer_handle_t*,
    const void* data, std::size_t len, microsal::tick_t timeout_ticks) noexcept;
microsal::result osal_stream_buffer_send_isr(microsal::active_traits::stream_buffer_handle_t*,
    const void* data, std::size_t len) noexcept;
std::size_t  osal_stream_buffer_receive(microsal::active_traits::stream_buffer_handle_t*,
    void* buf, std::size_t max_len, microsal::tick_t timeout_ticks) noexcept;
std::size_t  osal_stream_buffer_receive_isr(microsal::active_traits::stream_buffer_handle_t*,
    void* buf, std::size_t max_len) noexcept;
std::size_t  osal_stream_buffer_available(const microsal::active_traits::stream_buffer_handle_t*) noexcept;
std::size_t  osal_stream_buffer_free_space(const microsal::active_traits::stream_buffer_handle_t*) noexcept;
microsal::result osal_stream_buffer_reset(microsal::active_traits::stream_buffer_handle_t*) noexcept;

// ---- Message buffer ------------------------------------------------------
microsal::result osal_message_buffer_create(microsal::active_traits::message_buffer_handle_t*,
    void* buffer, std::size_t capacity) noexcept;
microsal::result osal_message_buffer_destroy(microsal::active_traits::message_buffer_handle_t*) noexcept;
microsal::result osal_message_buffer_send(microsal::active_traits::message_buffer_handle_t*,
    const void* msg, std::size_t len, microsal::tick_t timeout_ticks) noexcept;
microsal::result osal_message_buffer_send_isr(microsal::active_traits::message_buffer_handle_t*,
    const void* msg, std::size_t len) noexcept;
std::size_t  osal_message_buffer_receive(microsal::active_traits::message_buffer_handle_t*,
    void* buf, std::size_t max_len, microsal::tick_t timeout_ticks) noexcept;
std::size_t  osal_message_buffer_receive_isr(microsal::active_traits::message_buffer_handle_t*,
    void* buf, std::size_t max_len) noexcept;
std::size_t  osal_message_buffer_available(const microsal::active_traits::message_buffer_handle_t*) noexcept;
std::size_t  osal_message_buffer_free_space(const microsal::active_traits::message_buffer_handle_t*) noexcept;
microsal::result osal_message_buffer_reset(microsal::active_traits::message_buffer_handle_t*) noexcept;

// ---- Spinlock (gated by has_spinlock) ------------------------------------
microsal::result osal_spinlock_create(microsal::active_traits::spinlock_handle_t*) noexcept;
microsal::result osal_spinlock_destroy(microsal::active_traits::spinlock_handle_t*) noexcept;
microsal::result osal_spinlock_lock(microsal::active_traits::spinlock_handle_t*) noexcept;
bool         osal_spinlock_try_lock(microsal::active_traits::spinlock_handle_t*) noexcept;
void         osal_spinlock_unlock(microsal::active_traits::spinlock_handle_t*) noexcept;

// ---- Barrier (gated by has_barrier) --------------------------------------
microsal::result osal_barrier_create(microsal::active_traits::barrier_handle_t*,
    std::uint32_t count) noexcept;
microsal::result osal_barrier_destroy(microsal::active_traits::barrier_handle_t*) noexcept;
microsal::result osal_barrier_wait(microsal::active_traits::barrier_handle_t*) noexcept;

// ---- Task notification (gated by has_task_notification) ------------------
microsal::result osal_task_notify(microsal::active_traits::thread_handle_t* handle,
    std::uint32_t value) noexcept;
microsal::result osal_task_notify_isr(microsal::active_traits::thread_handle_t* handle,
    std::uint32_t value) noexcept;
microsal::result osal_task_notify_wait(std::uint32_t clear_on_entry,
    std::uint32_t clear_on_exit, std::uint32_t* value_out,
    microsal::tick_t timeout) noexcept;

} // extern "C"
```

---

### Step 4.1 — Reuse `backend_timeout_adapter.hpp` for timed-native APIs

Backends that convert OSAL timeouts to native absolute-time forms should use:

```cpp
#include "../common/backend_timeout_adapter.hpp"
```

Then convert timeouts via the shared helper instead of per-backend ad-hoc logic:

```cpp
const struct timespec abs =
    microsal::detail::backend_timeout_adapter::to_abs_timespec(CLOCK_MONOTONIC, timeout_ticks);

const int poll_timeout_ms =
    microsal::detail::backend_timeout_adapter::to_poll_timeout_ms(timeout_ticks);
```

This preserves `NO_WAIT` / `WAIT_FOREVER` semantics and avoids overflow-prone
casts (for example when an API expects `int` milliseconds).

Current users: Linux, POSIX, QNX, and NuttX backends.

---

### Step 5 — Add to CMakeLists.txt

In the repository-root `CMakeLists.txt`, extend the backend selector block:

```cmake
elseif(_OSAL_BACKEND_UPPER STREQUAL "MYNEWRTOS")
    set(OSAL_BACKEND_SRC src/mynewrtos/mynewrtos_backend.cpp)
    set(OSAL_BACKEND_MACRO OSAL_BACKEND_MYNEWRTOS)
```

---

### Step 6 — Add to Kconfig (Zephyr only)

If building with west, add a Kconfig entry in `Kconfig`:

```kconfig
config MICRO_OSAL_BACKEND_MYNEWRTOS
    bool "MyNewRTOS"
    depends on MICRO_OSAL
    help
      Use the MyNewRTOS backend for MicrOSAL.
```

---

## Required Function Contract

### Clock functions

| Function                        | Contract                                                             |
|---------------------------------|----------------------------------------------------------------------|
| `osal_clock_monotonic_ms()`     | Returns ms since power-on; monotonically increasing; never negative; must not wrap when a narrow native tick counter does |
| `osal_clock_system_ms()`        | May return wall-clock time; may wrap on 32-bit systems              |
| `osal_clock_ticks()`            | Returns the OS tick count truncated to `tick_t`; wraps with `tick_t`, not with a narrower native counter |
| `osal_clock_tick_period_us()`   | Returns microseconds per tick; used by `clock_utils::ms_to_ticks()`; `0` is treated as 1 ms per tick |

The FreeRTOS backend extends `TickType_t` with the kernel tick-overflow count
sampled by `vTaskSetTimeOutState()`. When the two fields total fewer than
64 bits, a task critical section serializes sampling and accumulation of
the modular difference. For accurate elapsed time, call `osal_clock_ticks()`,
`osal_clock_monotonic_ms()` or `osal_clock_system_ms()` at intervals shorter
than one combined period, starting at boot. With 16-bit ticks and an 8-bit
overflow count at 1 kHz, this means less than 16,777.216 seconds between
reads (about 4.66 hours). Longer gaps can lose whole periods. Pairs of at
least 64 bits need no periodic sampling. All three calls require task context.

The ThreadX, PX5, Micrium, ChibiOS and CMSIS-RTOS v1/v2 clocks, and the
`osal_clock_ticks()` of embOS and NuttX, extend their native counter to 64 bits
with `microsal::detail::tick_extender` (`src/common/tick_extender.hpp`). It is
lock-free and callable from any context, including ISRs, but it only sees the
wraps it samples, and the backends do not start a timer to sample for you:

> **Read requirement:** an OSAL clock read that uses the extender must complete
> at least once per half wrap of the native counter (2^(N-1) ticks for an N-bit
> counter), starting from boot. A longer gap loses whole wraps and the clock
> jumps backwards.

| Backend | Native counter | Half-wrap window |
|---|---|---|
| ThreadX, PX5 | `tx_time_get()` (`ULONG`, 32-bit on 32-bit ports) | 24.8 days at 1 kHz; 248 days at the default `TX_TIMER_TICKS_PER_SECOND` of 100 |
| Micrium | `OSTimeGet()` (`OS_TICK`, 32-bit) | 24.8 days at 1 kHz |
| CMSIS-RTOS2 | `osKernelGetTickCount()` (32-bit) | 24.8 days at 1 kHz |
| CMSIS-RTOS v1 | `osKernelSysTick()` (32-bit at `osKernelSysTickFrequency`) | 2^31 / frequency: 13.4 s at 160 MHz when it counts CPU cycles (RTX), 24.8 days at 1 kHz |
| ChibiOS | `chVTGetSystemTimeX()` (`CH_CFG_ST_RESOLUTION` bits) | 32-bit: 2.5 days at the default 10 kHz; 16-bit: 3.3 s at 10 kHz |
| embOS, `osal_clock_ticks()` only | `OS_TIME_GetTicks32()` | 24.8 days at 1 kHz; matters only when `tick_t` is 64-bit |
| NuttX, `osal_clock_ticks()` only | `clock_systime_ticks()` (32-bit without `CONFIG_SYSTEM_TIME64`) | 2^31 ticks; matters only when `tick_t` is 64-bit |

In each extended backend `osal_clock_monotonic_ms()`, `osal_clock_system_ms()`
and `osal_clock_ticks()` share one extender, so any of them satisfies the
requirement (embOS and NuttX: `osal_clock_ticks()` only). A 64-bit native
counter passes through unchanged. Native time-source resets or adjustments
(including `tx_time_set()` and `OSTimeSet()`) are unsupported while OSAL
clocks or deadlines are in use; the extender handles only natural rollover
and cannot reliably distinguish an adjustment from elapsed time.
Tick-to-millisecond conversion uses
`microsal::detail::ticks_to_ms()`, which rounds down to whole milliseconds and
saturates at `INT64_MAX` rather than wrapping. A zero frequency means 1 kHz.

The embOS monotonic clock is `OS_TIME_Get_us64()`, SEGGER's 64-bit timestamp.
Zephyr (`k_uptime_get()`), VxWorks, QNX, NuttX, Linux, POSIX (and INTEGRITY and
RTEMS, which reuse it) use 64-bit or `clock_gettime()` sources, and bare metal
keeps a 64-bit counter, so none of them has a read requirement. VxWorks ticks
come from `tick64Get()`.

### Timeout semantics

All blocking functions receive a `tick_t timeout_ticks` parameter:

- `microsal::WAIT_FOREVER` — block indefinitely.
- `microsal::NO_WAIT` — return immediately if not available.
- Any other value — block for at most *N* ticks, then return
  `error_code::timeout`.

### Compile-time tick compatibility guard

MicrOSAL can enforce that `microsal::tick_t` / `osal_tick_t` is not wider than the
backend's native timeout width.

- Guard macro: `OSAL_CFG_NATIVE_TICK_BITS` (`16`, `32`, or `64`)
- Enforced via `static_assert` in both C++ (`types.hpp`) and C (`osal_c.h`)
- OSAL tick type selection: `OSAL_CFG_TICK_TYPE_U16|U32|U64`

If violated, compilation fails with a clear error so mismatched timeout-width
configurations are caught early.

Zephyr integration sets this automatically from `CONFIG_TIMEOUT_64BIT`.
The Zephyr module exports its include directory and all Kconfig-derived
`OSAL_*` definitions through `zephyr_include_directories()` and
`zephyr_compile_definitions()`, so applications should not set them separately.
In Zephyr Kconfig, MicrOSAL exposes only 32-bit and 64-bit tick-width choices.
Zephyr can also enable strict mode via `CONFIG_MICRO_OSAL_STRICT_TICK_INFERENCE`.

For standalone CMake builds:

- `-DOSAL_NATIVE_TICK_BITS=AUTO` (recommended default)
  - Auto-maps to `64` for `LINUX|POSIX|NUTTX|QNX`
  - Auto-maps to `32` for other backends unless overridden
- `-DOSAL_FREERTOS_TICK_BITS=16|32|64` to override FreeRTOS AUTO mapping
- `-DOSAL_ZEPHYR_TIMEOUT_64BIT=ON|OFF` to hint Zephyr timeout width in
    standalone (non-west) builds
- `-DOSAL_TICK_WIDTH=16|32|64` to choose the OSAL API tick token width
    (the `16` option is intended for standalone/non-Zephyr builds)
- `-DOSAL_STRICT_TICK_INFERENCE=ON` to turn ambiguous AUTO inference into a
    hard CMake configure error (recommended for CI/release builds)

If AUTO cannot infer a configurable backend width precisely, MicrOSAL defaults
conservatively and emits a CMake warning with the override to use.

### FreeRTOS timer lifecycle

The V11.1.0 GCC POSIX simulator also requires cancellation cleanup around
condition waits: POSIX reacquires the event mutex before running cancellation
handlers. Without an unlock handler, deleting a suspended task can leave that
mutex locked forever. The Linux-hosted test target enables
`OSAL_FREERTOS_POSIX_CANCEL_CLEANUP` and GNU linker wraps for `pthread_cond_wait`
and `pthread_cond_timedwait`; normal return values and lock ownership are
preserved. This is simulator glue, not a production RTOS scheduling change or
a vendor-source patch. Other hosted simulator integrations must provide
equivalent cleanup or use an upstream kernel version containing the fix.

FreeRTOS timer reclamation requires
`INCLUDE_xTimerPendFunctionCall=1` and `INCLUDE_xTaskGetSchedulerState=1` in
`FreeRTOSConfig.h`; missing settings are rejected at compilation.
Timer destruction must run from a task with the scheduler running, not from
the timer daemon callback. Unsupported destruction retains ownership. Do not
destroy a C++ timer wrapper inside its callback: its destructor cannot return
the backend error to the caller.
Period changes also require a running scheduler and task context; calls from
the timer daemon return `not_supported`. Changing an inactive timer's period
does not deliver a callback or leave it running.

### Native timer reclamation boundary

Check `microsal::timer::can_reclaim_after_start` before choosing a transient timer
lifetime. ThreadX requires the default timer thread. Build without
`TX_TIMER_PROCESS_IN_ISR`. A close racing a callback can return `would_block`.
Retry after the callback returns. The kernel must finish dispatch before
the owning application releases its callback state.

On NuttX enable LPWORK and use a kernel providing `work_cancel_sync`.
Timer stop and close fence pending dispatch. Retry `would_block` after an
executing callback returns. Work queues require task-context submission.

PX5, Micrium, ChibiOS, embOS, VxWorks and both CMSIS
ports currently retain started timer handles and slots permanently; even a
failed start attempt crosses this conservative boundary. Stopping a timer is
not proof that an already-dispatched callback has finished. Keep its wrapper
and callback context alive when `close()` fails. Zephyr requires task context
and, on SMP, a timer that has never been started.

These restrictions must not be removed merely because a stop/delete function
returns success. A port needs SDK-backed evidence that callback dispatch and
rearm are quiescent before reusing storage. The period-change support matrix
and current native validation limits are in
[the release contract](RELEASE_CONTRACT.md).

### ISR variants

Functions suffixed `_isr` (e.g., `osal_semaphore_give_isr`) MUST be safe
to call from interrupt context.  If the underlying RTOS does not support
ISR-safe access, return `error_code::not_supported`.

### Null-safety

All public C functions must tolerate a `nullptr` handle pointer and return
`error_code::not_initialized` or an appropriate error rather than crashing.

---

## Bare-Metal Backend Reference

The `BAREMETAL` backend (`src/bare_metal/bare_metal_backend.cpp`) targets
systems with no OS at all — Cortex-M, RISC-V, or simulation environments
where no scheduler exists.  It provides the complete OSAL API surface, but
important constraints apply.

---

### Thread support boundary

Production bare-metal builds do not implement safe independent thread contexts.
Thread creation returns `error_code::not_supported`. Check
`microsal::thread::is_supported` or require `microsal::thread::require_support()` at
compile time. This also means a dedicated worker-thread work queue cannot be
created in a production bare-metal build.

Hosted tests enable `OSAL_BM_TEST_SELF_TICK` and use separate `ucontext` stacks
with cooperative scheduling. That path is test evidence only, not a context
switching implementation for Cortex-M or RISC-V.

---

### SysTick integration — required user action

On single-core Cortex-M, the backend saves and restores the interrupt mask
around 64-bit tick reads and increments. Custom `OSAL_BM_IRQ_LOCK` and
`OSAL_BM_IRQ_UNLOCK` hooks must mask the tick source, preserve nesting and
work inside the tick ISR. Keep tick access out of non-maskable handlers.
Hosted builds retain the atomic counter.

The bare-metal backend provides **two** tick-advance symbols.  The user's
SysTick handler (or equivalent) must call **exactly one** of them:

| Symbol | When to use |
| --- | --- |
| `osal_baremetal_tick()` | Clock and semaphore wakeups only; timers are **not** advanced |
| `osal_baremetal_tick_with_timers()` | Clock, semaphore wakeups, **and** software timer callbacks |

If `osal_baremetal_tick()` is called instead of `osal_baremetal_tick_with_timers()`,
`microsal::timer` objects will never fire.  Both symbols are `extern "C"` with
`noexcept`.

---

### Blocking semantics are spin/yield loops

All timed-blocking functions (`mutex::try_lock_for`, `semaphore::take_for`,
`thread::sleep_for`, `memory_pool::allocate_for`, etc.) are implemented as
**busy-yield polling loops** — they call `microsal::thread::yield()` in a loop
until the condition is met or the deadline passes.  There is no OS-assisted
sleep.  On real hardware this means the CPU spins at full frequency during a
wait, which increases power consumption.

---

### Maximum task count

In hosted tests, the static task pool is `OSAL_BAREMETAL_MAX_TASKS` (default **8**). Attempting to
create more tasks returns `error_code::out_of_resources`.  There is no
compile-time resource reservation; callers must check the creation result.
Override the compile definition if more hosted tasks are needed:

```cpp
#define OSAL_BAREMETAL_MAX_TASKS 16
```

Similarly, `OSAL_BM_MAX_TIMERS` (default **8**) caps the software timer pool.

---

### Critical section macros

The backend defines default critical sections:

| Target | Macro | Effect |
| --- | --- | --- |
| ARM Cortex-M (`__arm__` or `__ARM_ARCH`) | `cpsid i` / `cpsie i` | Disable/enable all interrupts |
| All other hosts | No-op | No interrupt masking |

The no-op fallback is safe for single-core hosted simulation but **incorrect**
for real multi-core bare-metal targets.  Override before the `#include` that
triggers the backend:

```cpp
#define OSAL_BM_ENTER_CRITICAL()  my_irq_disable()
#define OSAL_BM_EXIT_CRITICAL()   my_irq_enable()
```

These macros remain a backend-internal blunt tool.  The public
`microsal::irq_mask_guard` API uses token-based save/restore hooks instead:

```cpp
#define OSAL_BM_IRQ_STATE_T       unsigned int
#define OSAL_BM_IRQ_LOCK()        my_irq_save()
#define OSAL_BM_IRQ_UNLOCK(state) my_irq_restore(state)
```

If those hooks are not provided, MicrOSAL enables `microsal::irq_mask_guard` by
default on Cortex-M builds (PRIMASK save/restore) and on hosted
`OSAL_BM_TEST_SELF_TICK` validation builds (no-op token).  On other bare-metal
targets without custom hooks, `microsal::irq_mask_guard::is_supported` remains
`false`.

Include `<microsal/irq_mask_guard.hpp>` explicitly; the `microsal.hpp` umbrella omits
this optional helper. Its default implementation uses out-of-line backend
hooks, except that custom bare-metal save/restore hooks always dispatch inline.
Application-only BSP hook definitions therefore work even when the backend
library was compiled without them. `OSAL_CFG_INLINE_IRQ_GUARD=1` selects inline
calls for the other paths and requires the corresponding RTOS SDK headers at
the inclusion site.

Example integration for a target BSP wrapper header:

```cpp
// board_osal.hpp
#pragma once

#include <stdint.h>
#include "board_irq.h"

#define OSAL_BACKEND_BAREMETAL
#define OSAL_BM_IRQ_STATE_T       uint32_t
#define OSAL_BM_IRQ_LOCK()        board_irq_save()
#define OSAL_BM_IRQ_UNLOCK(state) board_irq_restore(state)

#include <microsal/microsal.hpp>
#include <microsal/irq_mask_guard.hpp>

inline void update_shared_registers() noexcept
{
    microsal::irq_mask_guard guard;
    // short, non-blocking register update here
}
```

The save/restore hooks must be visible before including `microsal.hpp`
(or `osal/irq_mask_guard.hpp`) so the active backend can select the correct
implementation at compile time.

---

### Not-supported features

The following always return `error_code::not_supported` on bare-metal:

| Feature | Reason |
| --- | --- |
| `microsal::wait_set` | Requires OS-level event demultiplexing (e.g. epoll); use `microsal::object_wait_set` for portable OSAL-object multiplexing |
| `microsal::spinlock` | No native SMP spinlock primitive; use `microsal::mutex` or a target-specific IRQ-masked critical section instead |
| `osal_work_queue_submit_from_isr` | Same |

If a bare-metal code path must refuse those native-only features at compile
time, call the corresponding helper (`microsal::wait_set::require_support()`,
`microsal::spinlock::require_support()`, etc.) instead of relying on the runtime
error path.

---

### Emulated primitives on bare-metal

All "advanced" primitives are emulated on top of the bare-metal mutex and
semaphore (which are themselves spin-based):

| Primitive | Implementation |
| --- | --- |
| `condvar` | `emulated_condvar.inl` (Birrell: guard mutex + semaphore array) |
| `work_queue` | `emulated_work_queue.inl` (cooperative thread + ring buffer) |
| `memory_pool` | `emulated_memory_pool.inl` (bitmap + mutex + counting semaphore) |
| `rwlock` | `emulated_rwlock.inl` (mutex + condvar + reader counter) |
| `barrier` | `emulated_barrier.inl` (mutex + condvar + generation counter) |
| `event_flags` | `emulated_event_flags.inl` (mutex + per-waiter semaphore array) |
| `stream_buffer` | `emulated_stream_buffer.inl` (SPSC ring + binary semaphores) |
| `message_buffer` | `emulated_message_buffer.inl` (length-prefixed SPSC ring) |
