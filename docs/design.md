# MicrOSAL — Architecture & Design

## Overview

The Micro Operating System Abstraction Layer (OSAL) provides a thin,
compile-time-selected interface built on MicrOSAL's required C++ feature set across
seventeen backends:

| Backend | Target | File |
| --- | --- | --- |
| `FREERTOS` | FreeRTOS | `src/freertos/freertos_backend.cpp` |
| `ZEPHYR` | Zephyr RTOS | `src/zephyr/zephyr_backend.cpp` |
| `THREADX` | Eclipse ThreadX | `src/threadx/threadx_backend.cpp` |
| `PX5` | PX5 RTOS (ThreadX superset) | `src/px5/px5_backend.cpp` |
| `POSIX` | POSIX threads and synchronization | `src/posix/posix_backend.cpp` |
| `LINUX` | Linux ≥ 4.11 (extends POSIX) | `src/linux/linux_backend.cpp` |
| `BAREMETAL` | No OS — single-context primitives; hosted test-only cooperative threads | `src/bare_metal/bare_metal_backend.cpp` |
| `VXWORKS` | VxWorks 7 (Wind River) | `src/vxworks/vxworks_backend.cpp` |
| `NUTTX` | Apache NuttX ≥ 12 | `src/nuttx/nuttx_backend.cpp` |
| `MICRIUM` | Micrium µC/OS-III | `src/micrium/micrium_backend.cpp` |
| `CHIBIOS` | ChibiOS/RT ≥ 21 | `src/chibios/chibios_backend.cpp` |
| `EMBOS` | SEGGER embOS | `src/embos/embos_backend.cpp` |
| `QNX` | QNX Neutrino RTOS | `src/qnx/qnx_backend.cpp` |
| `RTEMS` | RTEMS (POSIX profile) | `src/rtems/rtems_backend.cpp` |
| `INTEGRITY` | Green Hills INTEGRITY (pthread profile) | `src/integrity/integrity_backend.cpp` |
| `CMSIS_RTOS` | ARM CMSIS-RTOS v1 | `src/cmsis_rtos/cmsis_rtos_backend.cpp` |
| `CMSIS_RTOS2` | ARM CMSIS-RTOS2 (v2) | `src/cmsis_rtos2/cmsis_rtos2_backend.cpp` |

The typed bus and signal layer under `include/microsal/bus/` is an optional
header-only add-on. It is intentionally not included by `<microsal/microsal.hpp>`; core
applications can use MicrOSAL without including or instantiating the bus APIs.
The add-on composes existing OSAL primitives and does not add backend ABI hooks.
Its backend maturity and feature limits are tracked separately in
[`docs/bus/backends.md`](bus/backends.md).

---

## Design Principles

1. **No virtual functions** — all dispatch is resolved at compile-time via
    template traits, concepts, and `if constexpr`.

2. **No RTTI** — compile with `-fno-rtti`.

3. **No dynamic allocation on static-pool backends** — the static-pool
    embedded backends (FreeRTOS static mode, Zephyr, ThreadX, PX5,
    bare-metal) use exclusively static or caller-supplied storage.
    POSIX-family backends (POSIX, Linux, NuttX, QNX, RTEMS, INTEGRITY)
    allocate small control objects with `new` / pthread APIs because the OS
    itself manages process memory.  An optional
    `OSAL_FREERTOS_DYNAMIC_ALLOC` macro enables dynamic allocation for
    FreeRTOS if needed.

4. **No exceptions for error reporting** — callbacks passed to status
   combinators determine whether those calls are `noexcept`.

5. **Error reporting via `microsal::result`** — a small struct wrapping
   `microsal::error_code`.  Callers are expected to check the result.

---

## Config / Data Split (FLASH Placement)

MicrOSAL separates immutable creation parameters from mutable runtime state.
Static, constant-initialized descriptors can reside in FLASH when the linker
maps `.rodata` there. Handles, status, diagnostics and backend control objects
require writable storage. Check the target linker map for actual placement.

### Config structs

Examples of creation descriptors:

| Config struct | Primitive | Key fields |
| --- | --- | --- |
| `mutex_config` | `mutex` | `type`, `protocol`, `robustness`, `priority_ceiling` |
| `semaphore_config` | `semaphore` | `type`, `initial_count`, `max_count` |
| `timer_config` | `timer` | `callback`, `arg`, `period`, `mode`, `name` |
| `thread_config` | `thread` | `entry`, `arg`, `priority`, `affinity`, `stack`, `stack_bytes`, `name` |
| `work_queue_config` | `work_queue` | `stack`, `stack_bytes`, `depth`, `name` |
| `memory_pool_config` | `memory_pool` | `buffer`, `buf_bytes`, `block_size`, `block_count`, `name` |

Use a `constexpr` descriptor when the creation parameters are known at
compile time:

```cpp
static constexpr microsal::mutex_config mtx_cfg{microsal::mutex_type::recursive};
microsal::mutex m{mtx_cfg};
```

### Memory Analysis Tools

micrOSAL provides tools to calculate memory footprint during development:

- **`scripts/memory_footprint.py`**: Estimates selected static RAM costs using
  assumed per-object sizes and configurable pool counts. It does not measure
  target `sizeof`, linked firmware FLASH, or a linker map.
- **`cmake/MemoryReport.cmake`**: CMake integration for build-time memory
  reporting using `size` and `nm` tools. Reports describe the linked executable
  supplied by the integrator, including its SDK, startup code, and application.

Example usage:

```bash
# Analyze FreeRTOS backend pools
./scripts/memory_footprint.py --backend FREERTOS

# Calculate queue<uint32_t, 32> memory
./scripts/memory_footprint.py --queue 4 32
```

Treat calculator output as an estimate, not a “zero overhead” or firmware-size
claim. Measure representative object sizes and the final target ELF with the
same compiler, SDK, configuration, diagnostics mode, and linker settings used
for deployment. Zephyr CI publishes the Cortex-M4F test image section report;
that image includes the test application and Zephyr kernel and is not an
OSAL-only size delta. See [`scripts/README.md`](../scripts/README.md) for
measurement details.

### Constructor options

Primitives with configurable behavior support both concise and configuration-
based construction:

```cpp
microsal::mutex default_mutex;
microsal::mutex recursive_mutex{microsal::mutex_type::recursive};
microsal::mutex configured_mutex{mtx_cfg};
```

### C interface

The C API mirrors the pattern with `osal_*_config` structs and
`osal_c_*_create_with_cfg()` functions (C cannot overload):

```c
static const osal_mutex_config cfg = {.recursive = 0};
osal_mutex_handle mtx = {0};
osal_result_t status = osal_c_mutex_create_with_cfg(&mtx, &cfg);
```

### Embedded linker verification

If the compiler emits the descriptor as a separate symbol, check its section:

```sh
arm-none-eabi-objdump -t firmware.elf | grep mtx_cfg
```

---

## Compilation Model

### Single backend macro

Exactly one `OSAL_BACKEND_*` macro must be defined consistently across the
library and its consumers. In CMake, inherit it and the ABI options from the
library rather than defining them independently:

```cmake
target_link_libraries(myapp PRIVATE MicrOSAL::OSAL)
```

`include/microsal/backends.hpp` reads this macro and produces:

```cpp
using active_backend      = backend_linux;
using active_capabilities = capabilities<active_backend>;
using active_traits       = backend_traits<active_backend>;
```

Backend-backed primitives such as `microsal::mutex` and `microsal::semaphore` store
an opaque handle from `active_traits`.

### C-linkage bridge

Backend-backed primitives use internal `extern "C"` entry points, for example:

```cpp
extern "C" {
    microsal::result osal_mutex_create(microsal::active_traits::mutex_handle_t*, bool) noexcept;
    microsal::result osal_mutex_lock(microsal::active_traits::mutex_handle_t*, microsal::tick_t) noexcept;
}
```

> **Pure-C interface:** These `extern "C"` functions use C++ types in their
> signatures, so they are not callable from C.  A separate pure-C header
> (`include/microsal/osal_c.h`) and bridge (`src/common/osal_c.cpp`) provide
> C11-compatible wrappers.  See [docs/c_api.md](c_api.md) for details.

The selected backend supplies the definitions. For example, `mutex::checked_lock()`
checks initialization, selects the polling or blocking call and returns the
acquisition status. Higher-level helpers can
compose these wrappers without introducing new backend entry points.

---

## Key Types

### `microsal::tick_t`

An unsigned OS tick count, configured as 16, 32, or 64 bits through
`OSAL_TICK_WIDTH` (32 bits by default). Special values:

| Value | Meaning |
| --- | --- |
| `microsal::WAIT_FOREVER` | Block indefinitely |
| `microsal::NO_WAIT` | Non-blocking / immediate timeout |

### `microsal::result`

```cpp
struct result {
    constexpr result() noexcept = default;
    constexpr result(error_code code) noexcept : code_(code) {}
    constexpr bool ok() const noexcept { return code_ == error_code::ok; }
    constexpr error_code code() const noexcept { return code_; }
    constexpr explicit operator bool() const noexcept { return ok(); }

private:
    error_code code_{error_code::ok};
};
constexpr result ok() noexcept { return {}; }
```

This abbreviated view omits comparison and chaining methods. The C++20
`and_then`, `transform`, and `or_else` helpers are status-only and require
`result`-returning callbacks. `transform` is a status-chaining synonym, not a
value-mapping operation. Standard value/error chaining is available through
`to_expected()` with a supporting standard library; see the
[optional C++ feature contracts](RELEASE_CONTRACT.md).

### `clock_utils`

Defined in `include/microsal/clock.hpp`.  The key function:

```cpp
static tick_t ms_to_ticks(milliseconds ms) noexcept;
```

Fixed millisecond backends such as POSIX/Linux use the duration directly.
Zephyr uses the configured tick frequency to avoid losing fractional
microseconds. Other backends supply `osal_clock_tick_period_us()`; for
FreeRTOS the period derives from `configTICK_RATE_HZ`.

---

## Capability Flags

`capabilities<Backend>` contains `static constexpr` feature flags and resource
limits that gate advanced features at compile time:

```cpp
if constexpr (microsal::active_capabilities::has_timed_mutex) {
    microsal::mutex::checked_lock_guard guard{m, microsal::milliseconds{50}};
    if (guard.owns_lock()) {
        // Critical section for a non-robust mutex.
    }
}
```

The complete per-backend table, including queue item limits and timer-reclamation
policy, is generated from the capability definitions:
[capability_matrix.md](capability_matrix.md). Run
`python3 scripts/capability_matrix.py --check` to verify it is current.

### Compile-time support helpers

Capability flags remain the primary way to branch portable code with
`if constexpr`, but native-only or optional wrappers also expose explicit
support helpers:

- `microsal::spinlock::is_supported` / `require_support()`
- `microsal::wait_set::is_supported` / `require_support()`
- `microsal::timer::is_supported` / `require_support()`
- `microsal::delayable_work::is_supported` / `require_support()`
- `microsal::high_resolution_clock::is_supported` / `require_support()`
- `microsal::thread::supports_timed_join`, `supports_affinity`,
    `supports_dynamic_priority`, `supports_task_notification`,
    `supports_suspend_resume`, `supports_stack_watermark`,
    `supports_execution_time`, `supports_cpu_load_stats`,
    `supports_current_cpu`, plus matching `require_*_support()` helpers

Use these when a code path must fail the build on unsupported backends instead
of falling back to the runtime `error_code::not_supported` path.

`microsal::thread` also exposes capability-gated execution-context queries for
thread identity and scheduling state: `id()`, `get_priority()`,
`get_affinity()`, `current_id()`, `current_priority()`,
`current_affinity()`, `current_cpu()`, and the matching
`microsal::this_thread::get_*` wrappers. Unsupported backends return
`error_code::not_supported` for value queries and `INVALID_THREAD_ID` for
identity queries.

Two practical rules follow from the current architecture:

- `microsal::barrier` is a portable feature because MicrOSAL supplies a shared
    emulation where the kernel lacks a native barrier.
- `microsal::wait_set` and `microsal::spinlock` remain native-only APIs; prefer
    `microsal::object_wait_set` and `microsal::mutex` when portability matters.

### Thread-local data

`microsal::thread_local_data` provides key-based, per-thread pointer storage that is
independent of backend-native TLS APIs. It is implemented as a portable
header-only emulation using C++ `thread_local` and a small key registry.

On POSIX-compatible backends (POSIX, Linux, NuttX, QNX, RTEMS, INTEGRITY), native pthread TLS
can be enabled with:

`-DOSAL_THREAD_LOCAL_USE_NATIVE=1`

For FreeRTOS builds, the same switch enables task-local storage slots when
`configNUM_THREAD_LOCAL_STORAGE_POINTERS > 0`.

Native mode is intentionally opt-in because key lifecycle details may differ
from the default emulation contract.

To query backend-native availability independently of emulation support, use:

`microsal::has_native_thread_local_data<microsal::active_backend>`

Key properties:

- No backend glue required (works uniformly through the C++ layer).
- Per-thread isolation (each thread sees its own value for the same key).
- Key reuse safety via generation counters (stale values are invalidated).
- Bounded key count via `OSAL_THREAD_LOCAL_MAX_KEYS` (default 16).

API surface:

- `thread_local_data::valid()`
- `thread_local_data::set(void*)`
- `thread_local_data::get()`

---

## Work Queue

`microsal::work_queue` provides a deferred-execution model: application code submits
lightweight work items (function pointer + void* argument) and a dedicated worker
thread executes them in FIFO order.

### Work Queue API Surface

| Method | Description |
| --- | --- |
| `submit(fn, arg)` | Enqueue a work item for execution |
| `submit_from_isr(fn, arg)` | ISR-safe submit (native backends only) |
| `flush(timeout)` | Wait for the current work to complete or be cancelled |
| `cancel_all()` | Discard all pending (not yet executing) items |
| `pending()` | Number of items currently in the queue |
| `valid()` | True if the work queue was created successfully |

The pthread and shared emulated implementations capture the submitted count
under the queue mutex. A flush uses no ring slots, even when the queue is
full. A zero timeout only checks progress. After `cancel_all()`, discarded
items count as settled once any running callback returns. A successful
flush therefore does not prove every submitted callback ran. Quiesce
producers before cancellation or shutdown and keep running callbacks'
arguments alive until they return.

The shared emulation uses one binary semaphore wake per idle-to-active
transition. The worker clears its awake flag only while holding the queue
mutex and observing an empty ring. Cancelling queued work leaves any outstanding
wake intact. The worker removes one item at a time and runs it outside the
lock, so cancellation can still discard the remaining suffix. Both pthread
and emulated workers update progress after each callback and broadcast only
when flush waiters are registered.

### Work Queue Native vs Emulated

| Strategy | Backends | Implementation |
| --- | --- | --- |
| Native | Zephyr, NuttX | `k_work_queue`, `work_queue()` |
| Emulated (pthread) | POSIX, Linux, RTEMS, INTEGRITY | `posix_pthread_work_queue.inl` — dedicated pthread + ring buffer + `pthread_cond_t` |
| Emulated (OSAL) | Remaining backends, including VxWorks | `emulated_work_queue.inl` — worker thread + ring buffer + `microsal::condvar`; production bare-metal worker creation unsupported |

Compile-time detection:

```cpp
if constexpr (microsal::active_capabilities::has_isr_work_queue_submit) {
    const auto status = wq.submit_from_isr(handler, ctx);
    // Account for overflow or another submission error in the ISR.
    (void)status;
}
```

---

## Delayable Work

`microsal::delayable_work` provides a portable delayed-dispatch helper for
`microsal::work_queue`.  It intentionally models the common one-shot RTOS delayed
work pattern instead of exposing every backend's native work-item type.

Internally it is built from:

- `microsal::timer` to trigger after the requested delay
- `microsal::work_queue` to run the callback in task/thread context
- `microsal::mutex` to serialize schedule/reschedule/cancel updates
- atomic state transitions plus polling `flush()` so timer expiry remains safe on
    backends whose timer callbacks run in ISR context

### Delayable Work API Surface

| Method | Description |
| --- | --- |
| `schedule(delay)` | Arm the work item if it is currently idle |
| `reschedule(delay)` | Replace an existing armed delay before it has been queued |
| `cancel()` | Cancel a still-armed delay; returns `would_block` once queued/running |
| `flush(timeout)` | Wait until the delayed work reaches the idle state again |
| `close(timeout)` | Reclaim the timer and drain this item's queued/running callback |
| `scheduled()` | True only while the timer is armed |
| `pending()` | True while armed, queued, or currently running |
| `running()` | True only while the callback is executing |
| `valid()` | True if the helper was created successfully |

### Delayable Work Semantics

- Allocation-free and backend-independent.
- Exactly one delayed submission may be armed at a time.
- `cancel()` and `reschedule()` only act on the timer-armed state.
- Once the timer has queued the callback onto the work queue, the item is no
    longer cancellable because execution order belongs to the work queue.
- `valid()` is false on backends whose timer callbacks may run in ISR context
    unless the active work-queue backend supports ISR-safe submission.
- `close(timeout)` first closes the timer, providing the backend's callback
    quiescence barrier, then cancels any remaining arm and waits for this item's
    queued/running callback. It does not shut down or cancel unrelated queue work.
    The timeout bounds the drain wait, not synchronous backend timer destruction.
- Serialize close/destruction against other public operations. Keep the queue
    alive and draining, and never close from its worker or externally cancel the
    queued thunk. After timer reclamation `valid()` is false, including when
    draining times out; retain the object and argument and retry `close()`.
    Deferred dispatch errors are returned after draining and consumed once.
- Destruction calls `close(-1)` and invokes the fatal hook on unsafe cleanup rather
    than releasing callback context unsafely. Use checked close for recovery.
    A deferred dispatch error reported after safe reclamation is not fatal;
    use checked close or flush to observe work errors before destruction.
    Normal completion can still wait indefinitely if the worker cannot progress.
    On backends where `timer::can_reclaim_after_start` is false, started delayed
    work needs application-lifetime storage even after `cancel()` or `flush()`.

This keeps the abstraction thin while still covering the practical subset of
Zephyr `k_work_delayable` / FreeRTOS timer-plus-worker patterns that can be
implemented portably.

---

## Condition Variable

`microsal::condvar` provides the classic monitor-style condition variable.
A thread that holds an `microsal::mutex` may atomically release it and sleep
until another thread signals the condition.

### Condition Variable API Surface

| Method | Description |
| --- | --- |
| `wait(mutex&)` | Atomically unlock mutex, sleep, re-lock on wake |
| `wait_for(mutex&, ms)` | Timed wait; returns `true` if notified, `false` on timeout |
| `notify_one()` | Wake one waiting thread |
| `notify_all()` | Wake all waiting threads |
| `valid()` | True while the wrapper owns the condition variable |
| `close()` | Release the quiescent condition variable and retain ownership on failure |

### Condition Variable Native vs Emulated

| Strategy | Backends | Implementation |
| --- | --- | --- |
| Native | POSIX, Linux, NuttX, QNX, RTEMS, INTEGRITY, Zephyr, ChibiOS, VxWorks | `pthread_cond_t`, `k_condvar`, `condition_variable_t`, `condVarLib` |
| Emulated | FreeRTOS, ThreadX, PX5, Micrium, embOS, Bare-metal, CMSIS-RTOS, CMSIS-RTOS2 | Birrell's pattern (guard mutex + binary semaphore array) |

Compile-time detection:

```cpp
if constexpr (microsal::active_capabilities::has_native_condvar) {
    // native implementation in use
}
```

---

## Memory Pool

`microsal::memory_pool` allocates fixed-size blocks from caller-supplied storage.
The shared implementation returns blocks in constant time under the guard.
Allocation can scan up to one bitmap word per 32 configured blocks.

### Memory Pool API Surface

| Method | Description |
| --- | --- |
| `allocate()` | Allocate one block (non-blocking, returns `nullptr` if exhausted) |
| `allocate_for(ms)` | Allocate one block with timeout |
| `deallocate(block)` | Return a block to the pool |
| `available()` | Number of blocks currently free |
| `block_size()` | Size of each block in bytes |
| `valid()` | True while the wrapper owns the pool |
| `close()` | Release the quiescent pool and retain ownership on failure |

Return all blocks before closing. On failure keep the pool and storage alive
and retry only `close()`. Destruction invokes the fatal hook if cleanup fails.

The emulated allocator marks the last bitmap word’s padding as occupied
during creation. Its cursor skips words known to be full. Freeing a block
in an earlier word moves the cursor back under the same guard. A fragmented
pool can still require a scan of multiple words.

### Memory Pool Native vs Emulated

| Strategy | Backends | Implementation |
| --- | --- | --- |
| Native | CMSIS-RTOS, CMSIS-RTOS2 | `osPool`, `osMemoryPool` |
| Emulated | FreeRTOS, Zephyr, ThreadX, PX5, VxWorks, Micrium, ChibiOS, embOS, POSIX, Linux, NuttX, QNX, RTEMS, INTEGRITY, Bare-metal | Bitmap + OSAL mutex + counting semaphore |

Compile-time detection:

```cpp
if constexpr (microsal::active_capabilities::has_native_memory_pool) {
    // native block pool in use
}
```

---

## Ring Buffer

`microsal::ring_buffer<T, N>` is a compatibility alias for
`microutil::ring_buffer<T, N>`. The header-only SPSC queue has no OS
dependency. Its lock-free status depends on the target's index atomics.
New code can include `<microutil/ring_buffer.hpp>` directly. Rebuild
binaries that expose the former micrOSAL class in a compiled interface.

### Design

- Internal storage of `N + 1` elements with one sentinel slot.
- `std::atomic<std::size_t>` indices with acquire/release ordering.
- `T` must be trivially copyable and default constructible. `N` must
  be positive and leave room for the sentinel.

### Ring Buffer API Surface

| Method | Description |
| --- | --- |
| `try_push(v)` | Enqueue one item; returns `false` if full |
| `try_pop(v)` | Dequeue one item; returns `false` if empty |
| `peek(v)` | Read front without removing; returns `false` if empty |
| `size()` | Number of items currently in the buffer |
| `free()` | Number of free slots |
| `empty()` | True if buffer has no items |
| `full()` | True if buffer is at capacity |
| `capacity()` | Maximum number of items (`N`) |
| `reset()` | Clear the buffer (single-thread only) |

Usage:

```cpp
microsal::ring_buffer<int, 64> rb;
rb.try_push(42);
int val;
rb.try_pop(val);  // val == 42
```

---

## Read-Write Lock

`microsal::rwlock` provides multiple-reader / single-writer semantics.  Multiple
readers may hold the lock concurrently; a writer requires exclusive access.

### Read-Write Lock API Surface

| Method | Description |
| --- | --- |
| `read_lock()` | Acquire shared (read) access — blocking |
| `read_lock_for(ms)` | Timed shared lock |
| `read_unlock()` | Release read lock |
| `write_lock()` | Acquire exclusive (write) access — blocking |
| `write_lock_for(ms)` | Timed exclusive lock |
| `write_unlock()` | Release write lock |
| `valid()` | True while the wrapper owns the lock |
| `close()` | Release a quiescent lock and retain ownership on failure |

RAII guards:

```cpp
microsal::rwlock rw;
{ microsal::rwlock::read_guard  rg{rw}; /* shared read */ }
{ microsal::rwlock::write_guard wg{rw}; /* exclusive write */ }
```

Both guards require successful acquisition and exactly one release.
See [guard failure handling](threading_model.md#read-and-write-guards).

### Read-Write Lock Native vs Emulated

| Strategy | Backends | Implementation |
| --- | --- | --- |
| Native | POSIX, Linux, NuttX, QNX, RTEMS, INTEGRITY | `pthread_rwlock_t` |
| Emulated | All other 11 backends | OSAL mutex + condvar + reader counter |

Compile-time detection:

```cpp
if constexpr (microsal::active_capabilities::has_native_rwlock) {
    // native pthread_rwlock_t in use
}
```

---

## Event Flags

`microsal::event_flags` provides a shared bitmask synchronisation primitive.
Threads set, clear, or wait on individual bits within a 32-bit word.
Flags represent levels, not counts. A successful wait reports the requested
bits that matched before clearing. A failed wait writes zero to a supplied
output. An empty mask is invalid. Zephyr 4.3+ consumes matches under the
kernel lock; earlier kernels wait then clear, so a concurrent repost of the
same bit can coalesce. Use a queue when every occurrence matters.

Use `microsal::EVENT_BITS_MASK` for all usable bits. With FreeRTOS native ticks
of 16/32/64 bits, the low 8/24/32 event bits are available. Reserved masks
return `invalid_argument`. A successful FreeRTOS ISR set queues an update
for the timer task. A full command queue returns `out_of_resources`; keep
the group alive until deferred updates complete.

### Event Flags API Surface

| Method | Description |
| --- | --- |
| `set(bits)` | Set one or more bits (task context) |
| `clear(bits)` | Clear one or more bits |
| `get()` | Non-blocking read of current bits |
| `wait_any(bits, …)` | Block until **any** of the requested bits are set |
| `wait_all(bits, …)` | Block until **all** of the requested bits are set |
| `set_isr(bits)` | ISR-safe set (see ISR safety table) |
| `valid()` | True while the wrapper owns the event group |
| `close()` | Release a quiescent event group and retain ownership on failure |

### Event Flags Native vs Emulated

| Strategy | Backends | Implementation |
| --- | --- | --- |
| Native | FreeRTOS, Zephyr, ThreadX, PX5, Micrium, ChibiOS, embOS, CMSIS-RTOS2 (8) | `xEventGroup`, `k_event`, `tx_event_flags`, `osEventFlags`, etc. |
| Emulated | POSIX, Linux, Bare-metal, VxWorks, NuttX, QNX, RTEMS, INTEGRITY, CMSIS-RTOS (9) | OSAL mutex + per-waiter binary semaphore array (Birrell) |

Compile-time detection:

```cpp
if constexpr (microsal::active_capabilities::has_native_event_flags) {
    // native event group in use
}
```

---

## Mailbox

`microsal::mailbox<T>` models the common RTOS mailbox primitive as a single-slot,
typed handoff channel.  It is implemented as a thin header-only wrapper around
`microsal::queue<T, 1>`.

### Mailbox API Surface

| Method | Description |
| --- | --- |
| `send(item)` / `post(item)` | Blocking single-item handoff into the mailbox |
| `try_send(item)` / `try_post(item)` | Non-blocking send; returns `false` if occupied |
| `send_for(item, ms)` / `post_for(item, ms)` | Timed send |
| `send_isr(item)` | ISR-safe send when the active backend supports ISR queues |
| `receive(item)` | Blocking receive of the stored item |
| `try_receive(item)` | Non-blocking receive |
| `receive_for(item, ms)` | Timed receive |
| `receive_isr(item)` | ISR-safe receive when the active backend supports ISR queues |
| `peek(item)` | Read the current item without removing it |
| `empty()` / `full()` / `count()` | Single-slot occupancy queries |

### Mailbox Implementation

`microsal::mailbox<T>` adds no backend ABI surface of its own.  It inherits the
same type constraints and ISR/timed semantics as `microsal::queue<T, 1>` while
providing a more idiomatic mailbox API for single-value exchanges.  Because
`microsal::queue` is part of the required backend surface, mailbox support comes
along automatically on every backend once queue support is implemented
correctly.

Backends with a native mailbox primitive may route `queue<T, 1>` through that
primitive.  ChibiOS already does this: its queue backend is built on native
`mailbox_t` objects, so `microsal::mailbox<T>` is effectively native there while
retaining the same public API as every other backend.

C code uses the same model through `osal_c_queue_create(..., capacity = 1)`;
there is intentionally no dedicated mailbox handle in the C bridge.

---

## Stream Buffer

`microsal::stream_buffer<N, TriggerLevel>` provides a byte-oriented, blocking
single-producer / single-consumer (SPSC) ring buffer. Failed writes leave
the byte sequence unchanged, even on timeout or from an ISR.

Unlike `microsal::queue<T,N>` (item-oriented, typed), a stream buffer treats the
ring as a raw byte sequence — multiple bytes may be written or read per call,
and a **trigger level** controls how many bytes must accumulate before a
`receive()` can return data. When the trigger exceeds one, limit blocking
writes to `N - TriggerLevel + 1` bytes so a writer can make progress while
the reader waits for the threshold. C callers supply `capacity + 1` writable
bytes for the stream lifetime.

### Stream Buffer API Surface

| Method | Description |
| --- | --- |
| `send(data, len)` | Block until `len` bytes of space are available, then write |
| `try_send(data, len)` | Non-blocking write; returns `true` if all bytes were written |
| `send_for(data, len, ms)` | Timed write; returns `true` on success |
| `send_isr(data, len)` | ISR-safe write (non-blocking) |
| `receive(buf, max_len)` | Block until ≥ TriggerLevel bytes are available, then read |
| `try_receive(buf, max_len)` | Non-blocking read; returns bytes read (0 if below trigger) |
| `receive_for(buf, max_len, ms)` | Timed read; returns bytes read within timeout |
| `receive_isr(buf, max_len)` | ISR-safe read (non-blocking) |
| `available()` | Bytes currently in the ring |
| `free_space()` | Bytes that can be written without blocking |
| `reset()` | Discard all buffered data (single-thread only) |
| `valid()` | True while the wrapper owns the buffer |
| `close()` | Release the quiescent buffer and retain ownership on failure |

### Template Parameters

| Parameter | Meaning | Constraint |
| --- | --- | --- |
| `N` | Byte capacity (usable bytes) | N > 0 |
| `TriggerLevel` | Minimum bytes before `receive()` unblocks | 1 ≤ TriggerLevel ≤ N |

### Stream Buffer Implementation

All backends use `emulated_stream_buffer.inl`. Native FreeRTOS streams can
commit a prefix or read below the configured threshold. The shared ring
avoids those differences; it does not add a partial-write API.

The emulated implementation uses two binary semaphores — `data_sem` (signalled
when bytes become available) and `space_sem` (signalled when space is freed) —
and updates the ring's `head_` pointer atomically in a single release-store
after the complete write, preventing partial-frame visibility by the consumer.
FreeRTOS streams also consume one bounded control slot in both allocation
modes (`OSAL_FREERTOS_MAX_STREAM_BUFFERS`, default 8, unless overridden by
`OSAL_EMULATED_STREAM_BUFFER_POOL_SIZE`). Budget the two semaphores against
`OSAL_FREERTOS_MAX_SEMAPHORES` in static mode. ISR access requires
`has_isr_stream_buffer`, including lock-free indices.

Compile-time detection:

```cpp
if constexpr (microsal::active_capabilities::has_isr_stream_buffer) {
    return sb.send_isr(data, len);
}
```

Usage:

```cpp
microsal::stream_buffer<128> sb;   // 128-byte ring, trigger = 1
sb.send("hello", 5);           // blocks if ring is full
char rx[64];
std::size_t n = sb.receive(rx, sizeof(rx));  // blocks until ≥1 byte
```

---

## Message Buffer

`microsal::message_buffer<N>` provides a message-oriented blocking SPSC ring
modelled on FreeRTOS `xMessageBuffer` semantics.  Each send enqueues exactly
one indivisible message; each receive dequeues exactly one message.

Internally, each message is framed as:

```text
[ osal_mb_length_t (2 bytes) ][ payload bytes ]
```

This framing is transparent to the user.  The maximum payload per message is
`N - sizeof(osal_mb_length_t)` bytes.

### Message Buffer API Surface

| Method | Description |
| --- | --- |
| `send(msg, len)` | Block until the frame fits, then enqueue |
| `try_send(msg, len)` | Non-blocking enqueue; returns `true` on success |
| `send_for(msg, len, ms)` | Timed enqueue |
| `send_isr(msg, len)` | ISR-safe enqueue (non-blocking) |
| `receive(buf, max_len)` | Block until a complete message is available, then read |
| `try_receive(buf, max_len)` | Non-blocking read (0 if no complete message) |
| `receive_for(buf, max_len, ms)` | Timed read |
| `receive_isr(buf, max_len)` | ISR-safe read (non-blocking) |
| `next_message_size()` | Payload size of the next queued message (0 if empty) |
| `free_space()` | Maximum payload that can be enqueued without blocking |
| `reset()` | Discard all queued messages (single-thread only) |
| `valid()` | True while the wrapper owns the buffer |
| `close()` | Release the quiescent buffer and retain ownership on failure |

### Length-Prefix Type

The per-message length header type is `osal_mb_length_t` (`uint16_t` by
default).  Override before including `message_buffer.hpp` if any single
message can exceed 65 535 bytes:

```cpp
#define OSAL_MESSAGE_BUFFER_LENGTH_TYPE std::uint32_t
#include <microsal/message_buffer.hpp>
```

### Message Buffer Native vs Emulated

| Strategy | Backends | Implementation |
| --- | --- | --- |
| Native | FreeRTOS | `xMessageBufferCreate`, `xMessageBufferSendFromISR`, etc. |
| Emulated | All other 16 backends | Length-prefixed SPSC ring (`emulated_message_buffer.inl`) |

The emulated path uses a distinct `emu_mb_` symbol prefix (separate from the
`emu_sb_` prefix in `emulated_stream_buffer.inl`) to avoid anonymous-namespace
collisions when both `.inl` files are included in the same translation unit.

Truncation semantics: if the receive buffer (`max_len`) is smaller than the
stored message payload, the excess bytes are silently discarded — matching
FreeRTOS behaviour.

Compile-time detection:

```cpp
if constexpr (microsal::active_capabilities::has_native_message_buffer) {
    // native xMessageBuffer in use (FreeRTOS only)
}
```

Usage:

```cpp
struct Sensor { float value; uint32_t ts; };
microsal::message_buffer<128> mb;    // 128-byte ring, 126-byte max payload

Sensor s{42.0f, 1234};
mb.send(&s, sizeof(s));          // blocks until space available

Sensor rx{};
mb.receive(&rx, sizeof(rx));     // blocks until a message arrives
```

---

## `ms_to_ticks` Design (Implementation Note)

`clock.hpp` defines `clock_utils::ms_to_ticks()` as a static member function
in the class body, so it is implicitly `inline`. Primitive headers include
`clock.hpp` and call it directly, so header templates such as `queue<T,N>`
need no per-primitive or per-backend conversion definitions.

Conversion rounds up and saturates below `WAIT_FOREVER`; non-positive
durations become `NO_WAIT`. Backends with a fixed one-millisecond tick use
the millisecond count directly. Zephyr publishes `CONFIG_SYS_CLOCK_TICKS_PER_SEC`
as `capabilities<backend_zephyr>::fixed_tick_hz`, and `clock_utils` uses it
directly in both directions: at 32,768 Hz, one second is 32,768 ticks, not
33,334 ticks calculated from a truncated 30 us period. Without a 64-bit
cycle counter, the Zephyr high-resolution clock still uses millisecond
uptime and reports no finer than one millisecond or one tick, whichever is
coarser. It is not a hardware edge-capture API. Other backends query
`osal_clock_tick_period_us()`, which each backend's `.cpp` provides.

### Deadline Helper

`clock.hpp` also exposes a small header-only absolute-time helper for live
timeout checks in work loops:

- `microsal::monotonic_deadline` uses `microsal::monotonic_clock`
- `microsal::high_resolution_deadline` uses `microsal::high_resolution_clock`
- `osal_c.h` exposes matching C helpers: `osal_monotonic_deadline` with
    `osal_c_monotonic_deadline_after_ms()` and `osal_high_resolution_deadline`
    with `osal_c_high_resolution_deadline_after_us()`

The helper stores an absolute expiry and exposes `expired()` and `remaining()`
queries. Relative timeouts are rounded up to the clock resolution so a
non-zero timeout does not expire early due to duration truncation.

---

## Static Pool Sizing

Backend and shared-emulation pool limits are configurable through compile-time
macros. Their defaults, source locations, and Zephyr Kconfig overrides are
listed in the generated [configuration reference](configuration.md). Define
overrides consistently for the backend translation unit; these are not runtime
controls.

---

## Spinlock

`microsal::spinlock` provides a low-level, busy-wait mutual exclusion primitive
for contexts where sleeping is not permitted (e.g. interrupt service routines
or real-time critical sections).  It is intentionally minimal — no recursion,
no ownership transfer.

MicrOSAL intentionally does **not** emulate spinlocks.  Where native spinlock
support is unavailable the operations return `error_code::not_supported`, while
`microsal::spinlock::is_supported` and `microsal::spinlock::require_support()` provide
the compile-time branch or hard-fail option.

### Spinlock API Surface

| Method | Description |
| --- | --- |
| `is_supported` | `true` only on backends with a native spinlock implementation. |
| `require_support()` | Emit a compile-time diagnostic when native spinlocks are mandatory. |
| `lock()` | Acquire the spinlock; busy-waits until free.  Returns `result::ok()` or `not_supported`. |
| `try_lock()` | Non-blocking attempt.  Returns `true` if acquired, `false` otherwise. |
| `unlock()` | Release the spinlock.  No-op when the unsupported path is active. |
| `valid()` | Returns `true` if the underlying native handle was initialised successfully. |

RAII helper: `microsal::spinlock::lock_guard g{sl};` acquires on construction and
releases on destruction.

### Spinlock Native vs Unsupported Path

| Strategy | Backends | Implementation |
| --- | --- | --- |
| Native — `k_spinlock` | Zephyr | `src/zephyr/zephyr_spinlock.inl` |
| Unsupported path (`not_supported`) | All other 16 backends | `src/common/emulated_spinlock.inl` |

---

## Barrier

`microsal::barrier` implements a _rendezvous_ point: a fixed number of threads
(`count`) all call `wait()`, and none may proceed until every thread has
arrived.  One thread — the _serial thread_ — receives `error_code::barrier_serial`
from `wait()` to indicate it is responsible for any once-per-cycle
post-barrier work; all others receive `result::ok()`.

MicrOSAL treats barriers as a portable feature.  POSIX-family backends use
native `pthread_barrier_t`, while the remaining backends use a shared
generation-counter emulation built from `microsal::mutex` and `microsal::condvar`.
`has_barrier` therefore reflects portable availability, not just kernel-native
barrier APIs.

### Barrier API Surface

| Method | Description |
| --- | --- |
| `barrier(count)` | Construct a barrier for `count` threads.  `count == 0` is rejected as invalid. |
| `wait()` | Block until `count` threads have called `wait()`.  Returns `barrier_serial` for the serial thread and `ok` for all others. |
| `valid()` | True while the wrapper owns the barrier |
| `close()` | Release the quiescent barrier and retain ownership on failure |

### Barrier Native vs Emulated

| Strategy | Backends | Implementation |
| --- | --- | --- |
| Native — `pthread_barrier_t` | POSIX, Linux, NuttX, QNX, RTEMS, INTEGRITY | `src/common/posix/posix_barrier.inl` |
| Shared emulation — mutex + condvar + generation counter | FreeRTOS, Zephyr, ThreadX, PX5, Bare-metal, VxWorks, Micrium, ChibiOS, embOS, CMSIS-RTOS, CMSIS-RTOS2 | `src/common/emulated_barrier.inl` |

`error_code::barrier_serial` (value 14) mirrors the POSIX constant
`PTHREAD_BARRIER_SERIAL_THREAD` and identifies the serial thread.

---

## Thread Task Notification

`microsal::thread::notify()`, `notify_isr()`, and the static
`wait_for_notification()` implement a lightweight, lock-free event-delivery
mechanism that bypasses the scheduler queue.  A 32-bit value can be posted
to a thread's notification word and the recipient thread blocks until a
notification is pending.

This is most useful on RTOS kernels that provide native task-notification
primitives (FreeRTOS `xTaskNotify`, embOS task events).  On all other
backends the calls return `error_code::not_supported` (gated by
`has_task_notification`).  `microsal::thread::supports_task_notification` and
`require_task_notification_support()` provide the corresponding compile-time
query and hard-fail helper.

Both native backends follow FreeRTOS `eSetValueWithOverwrite` /
`xTaskNotifyWait` semantics:

- Every post overwrites the notification word and marks it pending, so the
  last value wins and a value of 0 still wakes the waiter.
- A wait consumes the pending notification. `value_out` receives the word on
  success and also on timeout.
- `osal_task_notify_wait()`'s `clear_on_entry` bits are cleared only when
  nothing is pending, and its `clear_on_exit` bits only after a notification is
  received. The C++ wait clears the whole word after receipt.

embOS keeps a 32-bit word per micrOSAL thread and marks it pending with one
reserved task-event bit, `OSAL_EMBOS_NOTIFY_EVENT` (default: the top
`OS_TASKEVENT` bit). Define it to another single bit if the application already
uses that bit on micrOSAL threads; other task-event bits are neither consumed
nor reported by notification waits. Only threads created by micrOSAL have a
word: notifying another task returns `invalid_argument`, and waiting from one
returns `not_supported`.

For richer, backend-agnostic notification semantics that are not tied to a
specific thread object, use `microsal::notification<Slots>` below.

### Task Notification API Surface

| Method | Description |
| --- | --- |
| `notify(value = 0)` | Overwrite the thread's notification word with `value` and mark it pending, from a normal context. |
| `notify_isr(value = 0)` | Same as `notify()` from an ISR context (uses the RTOS ISR-safe variant). |
| `static wait_for_notification(timeout, value_out*)` | Block until a notification is pending or `timeout` expires. `value_out` receives the word, also on timeout; after receipt the word is cleared. |

### Task Notification Native vs Unsupported Path

| Strategy | Backends | Implementation |
| --- | --- | --- |
| Native — `xTaskNotify(eSetValueWithOverwrite)` / `xTaskNotifyWait` | FreeRTOS | Inline in `src/freertos/freertos_backend.cpp` |
| Native — per-thread word + reserved bit, `OS_TASKEVENT_Set` / `OS_TASKEVENT_GetSingleTimed` | embOS | Inline in `src/embos/embos_backend.cpp` |
| Unsupported path (`not_supported`) | All other 13 backends | `src/common/emulated_task_notify.inl` |

The shared contract checks in `tests/task_notify_contract.hpp` run in the
FreeRTOS simulator suite and in the embOS QEMU harness (`tests/embos/`).

---

## Portable Notification

`microsal::notification<Slots>` provides a small, allocation-free notification word
array with a pending bit per slot.  It captures the useful FreeRTOS-style
update modes without requiring a backend to expose native task-notification
hooks.

Unlike `microsal::thread::notify()`, this primitive is not bound to a specific
thread.  It is a standalone synchronisation object built from `microsal::mutex` and
`microsal::condvar`, so it works uniformly across all backends that support the core
OSAL substrate.

### Portable Notification API Surface

| Method | Description |
| --- | --- |
| `notify(value, action, index)` | Update one slot using `overwrite`, `no_overwrite`, `set_bits`, or `increment` |
| `wait(index, timeout, value_out, clear_on_entry, clear_on_exit)` | Wait for the slot's pending bit, optionally observing and clearing value bits |
| `pending(index)` | True if the slot currently has a pending notification |
| `peek(index)` | Read the slot value without consuming the pending state |
| `clear(bits, index)` | Clear selected bits without changing pending state |
| `reset(index)` | Clear both the slot value and its pending state |

### Portable Notification Semantics

- `overwrite` replaces the slot value and marks it pending.
- `no_overwrite` fails with `error_code::would_block` if the slot is already pending.
- `set_bits` ORs new bits into the slot and marks it pending.
- `increment` increments the slot value and marks it pending.

This gives MicrOSAL a portable superset of the simpler thread-bound
notification API while preserving the zero-allocation design.

---

## Object Wait Set

`microsal::object_wait_set` is a portable RTOS-object wait multiplexer for OSAL
objects that already expose non-destructive readiness queries.  It is distinct
from `microsal::wait_set`, which remains reserved for native descriptor/object wait
APIs such as Linux `epoll`, POSIX `poll`, and PX5 wait sets.

Code that genuinely requires a native descriptor wait can branch on
`microsal::wait_set::is_supported` or call `microsal::wait_set::require_support()`.

The current portable object wait-set supports:

- `microsal::queue<T, N>`
- `microsal::mailbox<T>`
- `microsal::event_flags` (wait-any or wait-all)
- `microsal::stream_buffer<N, TriggerLevel>`
- `microsal::message_buffer<N>`
- `microsal::work_queue`
- `microsal::delayable_work`
- `microsal::notification<Slots>`

Objects such as semaphores are intentionally not included yet because MicrOSAL
does not currently expose a non-destructive semaphore count/availability query.

### Object Wait Set API Surface

| Method | Description |
| --- | --- |
| `add(obj, id)` | Register a queue, mailbox, work_queue, or delayable_work |
| `add_any(flags, bits, id, clear_on_exit)` | Register an event-flags wait-any condition |
| `add_all(flags, bits, id, clear_on_exit)` | Register an event-flags wait-all condition |
| `add(stream_buffer, min_bytes, id)` | Register a stream-buffer readiness threshold |
| `add(notification, index, id, clear_on_exit)` | Register one notification slot |
| `remove(id)` | Remove a previously registered entry |
| `wait(ready_ids, max_ready, n_ready, timeout)` | Poll until one or more registered objects are ready |

### Object Wait Set Semantics

- Implemented entirely in portable C++.
- Reports readiness by registered integer ID.
- Does not consume queue or buffer data.
- Optional `clear_on_exit` support is provided for `event_flags` and
    `notification` entries.
- Uses a small polling interval (`OSAL_OBJECT_WAIT_SET_POLL_INTERVAL_MS`,
    default 1 ms) to stay backend-independent.

This is intentionally a conservative, portable complement to native wait-set
backends, not a replacement for OS-level descriptor waiting.

## Cooperative Cancellation

`microsal::stop_source` is a noncopyable, caller-owned cancellation state with
borrowed `microsal::stop_token` values. `request_stop()` sets a sticky stop request
and returns `true` only for the first request. It never terminates or deletes a
thread: worker code must observe its token, unwind its own resources, and return.
Registrations remain bounded, caller-owned and allocation-free. The source owns
an existing OSAL mutex and condition variable: static-pool backends remain
allocation-free; hosted backend primitives may use their existing control
allocations. There is no shared ownership, RTTI, virtual dispatch, or new
backend ABI surface in these helpers. Check `initialization_status()` (or
`status()`/`valid()`) before publishing a source or its token: mutex/condition
variable creation failures are preserved, not treated as absent cancellation.

The source **must outlive every token, callback and concurrent operation**.
Destroying a source does not request stop or wait for threads. Token copies
do not extend its lifetime. An empty token explicitly means no cancellation;
it is not an invalid-source fallback.

`microsal::stop_callback(token, function, argument)` installs a nonmovable,
caller-owned callback with signature `void(void*) noexcept`. Check `status()`:
a null function reports `invalid_argument`; exceeding the source's
`OSAL_STOP_SOURCE_MAX_CALLBACKS` (default 16) reports `overflow`. An empty
token succeeds without registering. Registration after stop runs the callback
synchronously before returning.

Request, register and unregister serialize on an existing OSAL mutex. Where the
backend accepts an explicit priority-inheritance protocol, the source requests
it; otherwise it uses the backend's native default. Contended acquisition blocks
the task on native OS kernels rather than spinning or relying on yield to
let a lower-priority holder run. Bare-metal retains its existing cooperative
mutex/condition-variable emulation; it does not provide preemptive
fixed-priority thread scheduling or native event-driven waiting. Callbacks
run outside it, synchronously on the requester (or late-registering thread).
Unregister removes the callback and, if execution is in flight, waits on the
source's condition variable. That wait atomically releases the source mutex
while blocked and re-acquires it to check completion, preventing callback
argument use-after-free without monopolizing a single-core fixed-priority CPU.
Completion state, list links and registration counts are all mutex-protected.
Only the sticky stop flag and sticky primitive-error status use atomic loads.
Callbacks must be short and nonblocking: do not destroy an executing callback
(including itself), wait for the requester, or form cycles of callback
completion dependencies. Concurrent repeat requests may return before the
first request finishes its callbacks; join/synchronize all source users before
destroying the source. Stop requests, token callback registration/destruction
and cancellable waits are **thread-context only**, not ISR-safe.

The checked `request_stop(first_request)` overload returns a `result` and reports
the first request separately through its output argument; the boolean
overload returns false on error, which is distinguishable from a repeat
request via `status()`. Tokens expose the same source `status()`, and callback
registration preserves initialization/locking failures. Primitive faults are
sticky for new requests/registrations, but unregister may retry cleanup.
`stop_callback::close(timeout)` is checked: a timeout or primitive error leaves
the callback alive for retry. Never destroy its argument until close succeeds.
Serialize close/destruction of the same registration in caller code; distinct
registrations may unregister concurrently. Completion uses condition-variable
broadcast and each waiter rechecks its own node, not a shared semaphore permit
that one waiter could consume on another's behalf.
The destructor waits for normal in-flight completion, but invokes the fatal
hook on a primitive cleanup error instead of retrying forever or abandoning a
referenced node. The default fatal hook calls `std::abort()`. Use checked close with a finite timeout and external recovery
before destruction where required. A callback that never returns can still
prevent normal destruction from completing. Late synchronous registrations
need no unregister operation once their constructor returns.

## Event-Driven Portable Object Waiting

`object_wait_set::wait(ids, count, timeout)` polls for readiness. The overload
`wait(signal, ids, count, timeout, token)` uses a caller-owned `microsal::wait_signal`
and a genuinely blocking native binary semaphore; it never creates a polling
worker and never sleeps periodically to check readiness. Pointer/capacity and
`std::span<int>` forms are available. A signal permits **one concurrent waiting
consumer** (`already_exists` otherwise), but any number of producers.

**Explicit notification contract:** after successfully mutating an observed
object so its readiness may change, every producer must call `signal.notify()`.
Object registration does not automatically subscribe to native events. Raw
C APIs, backend producers, timers and ISR producers do not notify this channel
unless the application explicitly wires them to do so. Omitting notifications
can leave an indefinite waiter blocked even when an object is ready.
The signal, objects, wait set and callback state must outlive every operation;
do not mutate wait-set registrations concurrently with waiting.
Before destroying a signal, quiesce all waiting consumers and notifying producers.
Its raw native semaphore participates in the global semaphore lifetime gauges:
successful creation acquires one live resource, and only successful native
destruction releases it. Destruction is best-effort;
a destroy failure leaves the diagnostic live count outstanding. Notification,
including ISR notification, does not update these ownership counters.

```cpp
microsal::queue<int, 4> inbox;
microsal::wait_signal changed;
microsal::stop_source stopping;       // Outlives the worker and its token.
microsal::object_wait_set objects;
// Check inbox.valid(), changed.status() and every result in production code.
(void)objects.add(inbox, 7);

// Producer:
if (inbox.send(42).ok()) {
    (void)changed.notify();        // Always after the successful mutation.
}

// Consumer:
int ids[4];
std::size_t count = 0;
auto status = objects.wait(changed, ids, 4, count,
                           microsal::milliseconds{-1}, stopping.get_token());
// Another thread can call stopping.request_stop(); blocked wait returns cancelled.
```

`wait_until_ready(signal, noexcept_predicate, timeout, token)` provides the same
protocol for other application readiness conditions. The predicate must be
nonblocking and safely synchronized with producers. It observes readiness;
it does not make a subsequent queue receive or lock acquisition cancellable.
Cancellation is checked before readiness on each loop and returns
`error_code::cancelled`; a stop arriving after that check can race with successful
readiness. Callbacks register **before the first probe**. Each loop samples a
generation before probing, rechecks it before blocking, and probes again after
a wake. The binary permit covers the check-to-block race and notifications
coalesce rather than accumulate unbounded permits. Generation is a 32-bit
wrapping hint, not an event count: producers still must use the actual object
state as the readiness source. Even generation wrap retains the semaphore wake.

Finite waits use one absolute monotonic deadline, with remaining duration passed
to the semaphore; unrelated notifications cannot restart the timeout. Negative
durations mean forever, zero means a readiness check only. Readiness results and
output truncation (including zero-capacity output success) match the polling
overloads. No observed queue/buffer data is consumed. Clear-on-exit probes
can consume matched state even when their identifiers do not fit.

`wait_signal::is_supported` and `require_support()` require a native blocking
semaphore as well as timed semaphore backend support. The bare-metal backend is
explicitly excluded, including hosted self-tick/scheduler test configurations:
its timed semaphore waits spin rather than block a native thread. Timed
semaphore support alone does not imply event-driven waiting support. Standalone
stop-source/token/callback operations remain available on bare-metal, in thread
context. Unsupported signal construction reports `not_supported`, not polling
fallback. `status()` preserves semaphore creation failures; wait and notification
errors are returned explicitly. Binary `overflow` is treated as a coalesced
notification because a wake permit already exists; other give failures poison
the channel and subsequent calls return the failure. A failed backend give
cannot guarantee waking an already-blocked native waiter: it is a backend fault,
not successful cancellation. There is no promise of an infinite cancellation
wake after such a failure. Applications that must remain bounded under backend
notification failure should provide a finite wait timeout or an independent
external recovery mechanism; a finite wait returns the sticky failure when its
native timeout wakes it.

ISR notification is a separate capability:
`wait_signal::isr_notification_supported` requires the backend's ISR semaphore
support and lock-free generation/error atomics. Only then may an ISR mutate
ISR-safe observed state and call `notify_from_isr()`; unsupported configurations
return `not_supported`. An ISR cannot request stop or wait. These helper APIs
add no native object subscription hooks and do not alter existing object or
backend handle layouts.
