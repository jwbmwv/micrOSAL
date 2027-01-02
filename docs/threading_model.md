# MicrOSAL — Threading Model

## Thread Lifecycle

```text
         microsal::thread t;
              │
              ▼
         t.create(cfg)        ──► OS creates thread; entry function runs
              │                   asynchronously
              ▼
         [running]
              │
              ├─► t.join()         Block caller until thread exits
              ├─► t.join_for(ms)   Block caller up to N ms
              ├─► t.join_until(tp) Block caller until absolute time point
              └─► t.detach()       Release thread; no join possible
```

When `join()` returns `microsal::ok()` the internal handle is cleared and the
`microsal::thread` object may be safely destroyed or re-used.

Creating through an already-owned thread handle returns `already_exists`
without overwriting the first thread. Linux/POSIX validate stack and scheduling
attributes before starting the entry function; an explicitly too-small stack
returns `invalid_argument` instead of silently using a default stack. Requested
Linux CPU affinity is applied through creation attributes rather than after the
thread starts. Thread names remain best-effort debug metadata. Retain the
`create()` result (also available as `initialization_status()`) and always join
or detach a successfully created thread before destroying its wrapper/stack.

Zephyr requires a caller-owned native stack created with its stack macros.
Missing/zero-sized stacks return `invalid_argument` without an assertion or
pool allocation; live handles are rejected before acquiring another thread slot.

Production bare-metal builds do not support thread creation:
`thread::is_supported` is `false` and `create()` returns `not_supported`.
The hosted self-tick test scheduler uses separate stacks and is not a target
context-switch port.

Detach is backend-dependent. Zephyr, ThreadX, PX5, Micrium, and embOS return
`not_supported` without releasing the live thread handle. Use `join()` before
destroying the wrapper or caller-owned stack. On ports supporting detach,
caller-owned stack storage must still outlive the detached thread.

### Joining and shutdown

Give a long-running entry a stop signal and wake any blocking wait before
joining. A join can wait forever if the entry never returns. A failed join
retains ownership. Keep the stack and argument alive and check the result
before reusing either. Check `thread::supports_timed_join` before relying on
a deadline.

ThreadX and PX5 poll for normal completion, sleeping one tick between checks.
Micrium waits for the entry to return before deleting the parked task.
VxWorks requires the native `taskWait` API. CMSIS-RTOS v1 lacks a join
operation. ChibiOS requires `CH_CFG_USE_WAITEXIT` for join. The latter two
configurations reject emulated work-queue creation when join is unavailable.

### Read and write guards

Check `rwlock::valid()` before first use. A constructed read or write guard
owns its lock. An unrecoverable acquisition error invokes the synchronization
hook before protected code can run. A release error invokes the same hook
without repeating the unlock. Use explicit checked operations when the
caller needs to handle failure and retain ownership for a retry.

### Work queues

1. Stop producers and serialize shutdown with all other queue operations.
   A callback must return to its worker. Never flush or shut down that
   worker from the callback itself. Self-call detection on FreeRTOS needs
   `INCLUDE_xTaskGetCurrentTaskHandle`.
2. Call `shutdown()` from the owner. On pthread and shared emulated queues
   it drains accepted, uncancelled work and joins the worker before releasing
   resources. A separate flush is unnecessary. A blocked callback can delay
   shutdown indefinitely.
3. Check the result. After a join failure the queue remains owned and stopped.
   Keep its wrapper, stack and callback arguments alive and retry shutdown.
   `valid()` indicates ownership and does not imply that submission is open.
   Successful shutdown is idempotent.

When cancellation satisfies a pending flush, pthread and shared emulated
queues broadcast while holding the queue mutex. After a transient failure
they retry the broadcast once, including when some waiters already woke.
Waiters recheck their snapshots. A persistent failure invokes
[platform recovery](RELEASE_CONTRACT.md#platform-recovery-for-synchronization-failures)
without waiting for a later submission.

### Timer callback lifetime

Stopping a timer can leave an in-flight callback. Check
`timer::can_reclaim_after_start` before choosing a short-lived timer.
Where it is false, even an attempted start can require application-lifetime
storage for the timer and callback arguments. Where it is true, serialize
control operations and check `close()` before freeing callback state.
After a watcher join failure, retain the timer and retry close. See the
[release contract](RELEASE_CONTRACT.md) for backend-specific restrictions.

---

## Priority Model

OSAL priority is a `priority_t` (`std::int32_t`) whose meaningful range is
`[PRIORITY_LOWEST, PRIORITY_HIGHEST]` = `[0, 255]`:

| OSAL value | Semantic |
| --- | --- |
| 0 | Lowest / idle |
| 128 (`NORMAL`) | Default application level |
| 255 (`HIGHEST`) | Highest real-time |

Values outside `[0, 255]` are clamped by every backend before mapping, so an
out-of-range request selects the nearest end of the range and never an invalid
native level (for example a Zephyr cooperative priority or a FreeRTOS priority
at or above `configMAX_PRIORITIES`).

Backends with a contiguous native range use the shared mapping in
`src/common/priority_mapping.hpp`. For a native range of `steps + 1` levels,
step 0 being the least urgent:

- forward: `step = clamp(p) * steps / 255` (floor), then converted to the
  native numbering (Zephyr, ThreadX, PX5 and Micrium invert it);
- reverse (`get_priority()`): `ceil(step * 255 / steps)`, the smallest OSAL
  value of that native level.

The reverse map makes `set_priority(get_priority())` an exact no-op for any
native range of up to 256 levels. When the native range is narrower than 256
values, several OSAL priorities share one native level, and `get_priority()`
returns the level's smallest value rather than the value that was set. For
example, Zephyr's default `CONFIG_NUM_PREEMPT_PRIORITIES=15` gives 14 steps,
so about 18 consecutive OSAL values share each level. Threads that must run at
distinct native priorities need OSAL values at least
`ceil(255 / steps)` apart (19 for that Zephyr default), and should confirm
this at startup by reading the priorities back.

| Backend | Native mapping | `get_priority()` |
| --- | --- | --- |
| Zephyr | Shared mapping onto preemptive `[zmax, 0]`, `zmax = CONFIG_NUM_PREEMPT_PRIORITIES - 1` | Level's smallest OSAL value |
| FreeRTOS | Shared mapping onto `[0, configMAX_PRIORITIES - 1]` | Level's smallest OSAL value |
| POSIX, RTEMS, Integrity | `SCHED_FIFO` via the shared mapping when `priority != NORMAL`; otherwise the inherited policy | Shared reverse map over the thread's policy range; `SCHED_OTHER` (min == max) always reads `NORMAL` |
| Linux | As POSIX | As POSIX |
| ThreadX, PX5 | Shared mapping onto `[TX_MAX_PRIORITIES - 1, 0]` | `not_supported` |
| Micrium | Shared mapping onto `[OS_CFG_PRIO_MAX - 2, 1]`; 0 (ISR handler task) and `OS_CFG_PRIO_MAX - 1` (idle) are never selected | `not_supported` |
| ChibiOS | Shared mapping onto `[LOWPRIO, HIGHPRIO]` | `not_supported` |
| QNX | Shared mapping onto `SCHED_RR [min, max]` | `not_supported` |
| NuttX | Clamped OSAL value passed 1:1, then clamped to `SCHED_RR [min, max]` | `not_supported` |
| embOS | Clamped OSAL value passed 1:1; 0 becomes 1 (lowest non-idle) | `not_supported` |
| VxWorks | `255 - clamp(p)` (0 is most urgent) | `not_supported` |
| CMSIS-RTOS | Buckets onto 7 `osPriority` values (Idle…Realtime) | `not_supported` |
| CMSIS-RTOS2 | Buckets onto 9 of the `osPriority_t` values (Idle…Realtime7) | `not_supported` |
| Bare-metal | Production threads are unsupported; hosted tests ignore priority | — |

Where `get_priority()` is `not_supported`, it writes `PRIORITY_NORMAL` to its output.

---

## Affinity

Thread pinning is gated behind `capabilities::has_thread_affinity`:

```cpp
if constexpr (microsal::active_capabilities::has_thread_affinity) {
    t.set_affinity(0x3); // pin to CPU 0 and CPU 1
}
```

`microsal::AFFINITY_ANY` (= `0`) means "no pin; let the scheduler decide."

---

## ISR Safety — Rules

ISR-safe support is backend-specific and should be treated as capability-gated.
The authoritative source is `include/microsal/capabilities.hpp`.

- `osal_semaphore_give_isr()` is available when `capabilities<backend_tag>::has_isr_semaphore` is `true`.
- `osal_queue_send_isr()` and `osal_queue_receive_isr()` are available when
   `capabilities<backend_tag>::has_isr_queue` is `true`.
- `osal_event_flags_set_isr()` is available when `capabilities<backend_tag>::has_isr_event_flags`
   is `true`. On shared-emulation backends it wakes only matching waiters and uses
   `osal_semaphore_give_isr()` where no native event-flags ISR primitive exists.
- `osal_work_queue_submit_from_isr()` is currently supported only on Zephyr.

Portable code should gate ISR paths with `if constexpr` on the capability flags
rather than assuming a fixed backend matrix.

**Thread functions** (`create`, `join`, `yield`, `sleep`) MUST NOT be called
from ISR context.

---

## Memory Model — Guarantee Table

| Primitive | Allocation | Stack owner |
| --- | --- | --- |
| `microsal::mutex` | Static pool on static-pool RTOS backends; heap-backed control object on POSIX-family backends (POSIX, Linux, NuttX, QNX, RTEMS, INTEGRITY) | N/A |
| `microsal::semaphore` | Static pool on static-pool RTOS backends; heap-backed control object on POSIX-family backends | N/A |
| `microsal::queue<T,N>` | Static `alignas(T) uint8_t storage_[N*sizeof(T)]` in object | Object itself |
| `microsal::mailbox<T>` | Embedded `queue<T,1>` storage inside the object | Object itself |
| `microsal::thread` | Static task/context storage on embedded RTOS backends; heap-backed pthread control object on POSIX-family backends. Embedded backends use caller-managed stack storage; POSIX-family backends may use caller-supplied or native pthread-managed stacks. | Caller / backend |
| `microsal::timer` | Static pool on static-pool RTOS backends; heap-backed control object on POSIX-family backends | N/A |
| `microsal::event_flags` | Static pool on native/static-pool and shared-emulation backends; CMSIS-RTOS2 stores a native `osEventFlagsNew()` handle in a fixed backend slot | N/A |
| `microsal::stream_buffer` | One shared control slot plus two binary semaphores per stream; semaphore allocation follows backend policy | Inline `N + 1` bytes in C++, caller-owned `capacity + 1` bytes in C |
| `microsal::wait_set` | Heap-backed native wait-set object on POSIX, Linux, RTEMS, and INTEGRITY; native PX5 wait-set; unsupported elsewhere. Use `microsal::object_wait_set` for portable OSAL-object waiting. | N/A |
| `microsal::barrier` | Heap-backed native pthread barrier on POSIX-family backends with native support; static-pool shared emulated barrier on other backends | N/A |
| `microsal::work_queue` | Native object or worker-thread wrapper. POSIX, Linux, RTEMS, and INTEGRITY use a heap-backed pthread worker; OSAL-thread based backends use caller-managed stack storage. | Caller / backend |
| `microsal::condvar` | Static pool / emulated object on static-pool RTOS backends; heap-backed native pthread object on POSIX-family backends | N/A |
| `microsal::memory_pool` | Static control pool (all backends); **backing buffer is caller-supplied** | Caller |
| `microsal::rwlock` | Static pool / emulated object on static-pool RTOS backends; heap-backed native pthread object on POSIX-family backends | N/A |
| `microsal::ring_buffer<T,N>` | Fully embedded in the object — **no OS dependency**, no heap, header-only | Object itself |

Notes:

- In FreeRTOS static mode, the first `sizeof(StaticTask_t)` bytes of
  `thread_config::stack` are used for the task control block; the remaining
  bytes form the usable task stack.
- In hosted bare-metal tests, each task uses a separate `ucontext` stack.
  Production bare-metal thread and worker-thread creation are unsupported.

## Backend Allocation Profiles

This matrix describes the current MicrOSAL backend implementations, not just the
native RTOS APIs in isolation. Some kernels expose their own compile-time
declaration macros, but the portable MicrOSAL API intentionally normalizes that
into a smaller set of storage models.

| Backend | Current MicrOSAL storage profile | What the application typically supplies | Notes |
| --- | --- | --- | --- |
| FreeRTOS | Static pool + caller-supplied storage by default | Thread / work-queue stack storage; queue, stream-buffer, message-buffer, and memory-pool backing storage | Defining `OSAL_FREERTOS_DYNAMIC_ALLOC` enables FreeRTOS dynamic-allocation paths for task/control objects. |
| Zephyr | Static pool + caller-supplied storage | Thread / work-queue stack storage; queue and memory-pool backing storage | Current backend keeps `k_mutex`, `k_sem`, `k_msgq`, `k_timer`, and related objects in fixed backend pools. |
| ThreadX | Static pool + caller-supplied storage | Thread / work-queue stack storage; memory-pool backing storage | Native queues use fixed aligned internal word storage to preserve exact byte copies; oversized configurations fail. |
| PX5 | Static pool + caller-supplied storage | Thread / work-queue stack storage; memory-pool backing storage | Same queue-storage model as ThreadX, with PX5 native wait-set support. |
| Bare-metal | Static pool + caller-supplied primitive storage | Queue and memory-pool backing storage | Production thread creation is unsupported. Separate-stack cooperative scheduling is hosted-test-only. |
| Micrium µC/OS-III | Static pool + caller-supplied storage | Thread stack storage; queue and memory-pool backing storage | Current backend uses fixed `OS_TCB`, `OS_MUTEX`, `OS_SEM`, `OS_Q`, and `OS_TMR` pools. |
| ChibiOS | Static pool + caller-supplied storage | Thread stack storage; mailbox / queue and memory-pool backing storage | Current backend uses fixed pools for threads, mutexes, semaphores, mailboxes, timers, events, and condvars. |
| embOS | Static pool + caller-supplied storage | Thread stack storage; queue and memory-pool backing storage | Current backend uses fixed pools for OS tasks and synchronization objects. |
| VxWorks | Native OS-managed objects | Thread configuration; any payload buffers required by higher-level fixed-storage wrappers | MicrOSAL calls `taskSpawn`, `semMCreate`, `semCCreate`, `msgQCreate`, and related native APIs directly; this is not a caller-supplied static-object model through the portable API. |
| CMSIS-RTOS v1 | Wrapper slot + native OS-managed objects | Depends on the underlying CMSIS port; memory-pool backing storage stays caller-supplied | MicrOSAL keeps fixed tracking slots, but queues/mutexes/timers are created through `os*Create` APIs, so true static declaration is not portable at the MicrOSAL layer. |
| CMSIS-RTOS2 | Wrapper slot + native OS-managed objects | Depends on the underlying CMSIS port; memory-pool backing storage stays caller-supplied | MicrOSAL keeps fixed tracking slots, but queues/mutexes/timers/event flags are created through `os*New` APIs. |
| POSIX | Heap-backed wrapper objects for many control primitives | Optional thread / work-queue stack storage; payload storage for fixed-storage wrappers such as `queue<T,N>` and `memory_pool` | The backend heap-allocates pthread / semaphore / timer / wait-set wrapper objects with `new`, even though several higher-level OSAL containers still embed their own payload storage. |
| Linux | Heap-backed wrapper objects for many control primitives | Optional thread / work-queue stack storage; payload storage for fixed-storage wrappers such as `queue<T,N>` and `memory_pool` | Same model as POSIX, with Linux-specific control objects such as `timerfd` / `epoll` wrappers allocated on the heap. |
| NuttX | Heap-backed wrapper objects for many control primitives | Optional thread stack storage; payload storage for fixed-storage wrappers such as `queue<T,N>` and `memory_pool` | NuttX uses native `work_queue()` API (LPWORK/HPWORK) for work queues, with task-only submission and mutex-protected slots. Other control objects use the POSIX-style wrapper model. |
| QNX | Heap-backed wrapper objects for many control primitives | Optional thread stack storage; payload storage for fixed-storage wrappers such as `queue<T,N>` and `memory_pool` | Same general model as the POSIX-family backends. |
| RTEMS | Heap-backed wrapper objects for many control primitives | Optional thread stack storage; payload storage for fixed-storage wrappers such as `queue<T,N>` and `memory_pool` | RTEMS currently builds through the shared POSIX-family backend implementation. |
| INTEGRITY | Heap-backed wrapper objects for many control primitives | Optional thread stack storage; payload storage for fixed-storage wrappers such as `queue<T,N>` and `memory_pool` | INTEGRITY currently builds through the shared POSIX-family backend implementation. |

Regardless of backend, the following APIs are intentionally fixed-storage at
the C++ surface:

- `microsal::queue<T,N>` and `microsal::mailbox<T>`
- `microsal::ring_buffer<T,N>`
- `microsal::stream_buffer<N>` and `microsal::message_buffer<N>`
- `microsal::memory_pool` backing storage
- `microsal::notification<Slots>`

On POSIX-family backends that does not mean the entire implementation is heap
free; it means the payload storage is caller-owned while the backend may still
allocate a small control object behind the handle.

### Queue storage layout

`queue<T,N>` embeds its ring buffer directly:

```cpp
alignas(T) uint8_t storage_[N * sizeof(T)];
```

This means the entire queue lives in the object (typically on the stack or in
BSS).  Items are copied in/out via `std::memcpy` — therefore `T` must satisfy:

- `std::is_trivially_copyable<T>`
- `std::is_standard_layout<T>`
- `N > 0`

These constraints are enforced via `static_assert` in `queue.hpp`.

---

## Cooperative Scheduling (Bare-metal)

The bare-metal backend implements a cooperative round-robin scheduler.
There is no pre-emption.

### Tick source

The application's SysTick (or equivalent) handler MUST call ONE of:

```cpp
extern "C" void osal_baremetal_tick();               // clock only
extern "C" void osal_baremetal_tick_with_timers();   // clock + timers
```

A typical ARM Cortex-M integration:

```cpp
extern "C" void SysTick_Handler() {
    osal_baremetal_tick_with_timers();
}
```

Hosted doctest builds for the bare-metal backend enable a test-only synthetic
tick/context helper so the suite can run under `ctest` without an external ISR.
Production bare-metal builds do not enable that helper; application code must
still drive one of the tick hooks above.

### Yielding

Tasks must call `osal_thread_yield()` (or sleep) periodically to allow other
tasks to run:

```cpp
void my_task(void*) {
    while (true) {
        do_some_work();
        osal_thread_yield();  // cooperate
    }
}
```

`osal_thread_sleep_ms(N)` busy-waits by calling `osal_thread_yield()` in a
loop until `N` ticks have elapsed.

### Limitations

- No pre-emption; starvation is possible if a task never yields.
- Stack switching is **not** performed — each task runs on the call stack of
  the initial scheduler invocation.  For independent stacks, use a proper
  port with context-switch assembly.
- Priority is ignored; tasks are scheduled in creation order.
- Affinity is not supported.

---

## Thread Stack Sizing

As a baseline, the following minimum stack sizes are recommended:

| Use case | Min stack (bytes) |
| --- | --- |
| Simple compute loop, no I/O | 512 |
| Uses `printf` / `std::ostream` | 2048 |
| Uses C++ exceptions (not OSAL!) | 4096 |
| Deeply recursive algorithms | 8192+ |

Guard pattern: the bare-metal backend writes `0xDEADBEEF` to the stack base
during initialisation for manual overflow detection.

---

## Common Pitfalls

1. **Self-join** can fail or deadlock. Have a different thread join the worker.

2. **Destroying an `microsal::mutex` while locked** — undefined behaviour on all
   backends.  Always `unlock()` before `destroy()`.

3. **ISR gives semaphore faster than consumer takes** — the semaphore count
   will climb until the next `take()`.  Size counting semaphores by the
   maximum burst depth.

4. **Queue full in ISR** — `send_isr` returns `false`; the ISR cannot
   block.  Size the queue appropriately or discard with a counter.

5. **Using `queue<T,N>` with non-trivially-copyable T** — compile error via
   `static_assert`.  Wrap the non-trivial type in a pointer or use an index.
