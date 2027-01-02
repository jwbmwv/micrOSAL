# C Interface Layer

C11 modules can use MicrOSAL through `microsal/osal_c.h`. Compile the caller as C
and link with the matching C++ library and runtime.

---

## Files

| File | Purpose |
| --- | --- |
| `include/microsal/osal_c.h` | Pure C11 header — types, constants, functions |
| `src/common/osal_c.cpp` | C++20 bridge — thin wrappers → backend calls |

`osal_c.h` is self-contained; it does **not** `#include` any C++ headers.
Both C and C++ translation units can include it (guarded by `extern "C"`).

---

## Design

### Handle layout compatibility

Backend-backed C handles use a single opaque pointer:

```c
typedef struct { void* native; } osal_mutex_handle;
```

The C++ handles (`microsal::active_traits::mutex_handle_t`, …) have the
identical layout.  The bridge implementation `reinterpret_cast`s between
the two — no copying, no allocation.  Layout compatibility is enforced at
compile time by `static_assert`s in `osal_c.cpp` that verify matching
`sizeof` and `alignof` for every handle pair.

`osal_tls_key_handle` stores a key index and validity flag.
`osal_notification_handle` is a composite pure-C helper
struct built from existing C `mutex`/`condvar` handles plus caller-supplied
slot state. `osal_delayable_work_handle` is a composite helper built from a
timer, mutex, condition variable, borrowed work queue and inline dispatch state.

Initialize handles to zero before first creation (`osal_mutex_handle m = {0};`).
Creating a core resource through a handle which still owns a resource returns
`OSAL_ALREADY_EXISTS`. Destroy, join or detach the existing resource before
reuse and check the result. Never pass an uninitialized or
copied owning handle. Apply zero-initialization to composite helper handles
as well, including their nested primitive handles.

`osal_c_mutex_create_with_policy` accepts a separate policy descriptor.
Explicit policies are never silently substituted: unsupported
requests return `OSAL_NOT_SUPPORTED`. Robust acquisition can return
`OSAL_OWNER_DIED` **while owning the lock**; repair protected state, call
`osal_c_mutex_consistent`, then unlock. Unlocking without repair permanently
marks the mutex unrecoverable. Use the checked C++ guard for equivalent ownership
tracking; ordinary boolean/convenience locking is unsuitable for robust mutexes.

The delayable-work handle includes a generation-tagged state and split
deadline fields so stale timer callbacks cannot consume a replacement arm.

### Error code mapping

The C return type is `osal_result_t` (`int32_t`).  Values match the C++
`microsal::error_code` enum one-to-one:

| C constant | Value | C++ equivalent |
| --- | --- | --- |
| `OSAL_OK` | 0 | `microsal::error_code::ok` |
| `OSAL_TIMEOUT` | 1 | `microsal::error_code::timeout` |
| `OSAL_WOULD_BLOCK` | 2 | `microsal::error_code::would_block` |
| `OSAL_INVALID_ARGUMENT` | 3 | `microsal::error_code::invalid_argument` |
| `OSAL_NOT_SUPPORTED` | 4 | `microsal::error_code::not_supported` |
| `OSAL_OUT_OF_RESOURCES` | 5 | `microsal::error_code::out_of_resources` |
| `OSAL_PERMISSION_DENIED` | 6 | `microsal::error_code::permission_denied` |
| `OSAL_ALREADY_EXISTS` | 7 | `microsal::error_code::already_exists` |
| `OSAL_NOT_INITIALIZED` | 8 | `microsal::error_code::not_initialized` |
| `OSAL_OVERFLOW` | 9 | `microsal::error_code::overflow` |
| `OSAL_UNDERFLOW` | 10 | `microsal::error_code::underflow` |
| `OSAL_DEADLOCK_DETECTED` | 11 | `microsal::error_code::deadlock_detected` |
| `OSAL_NOT_OWNER` | 12 | `microsal::error_code::not_owner` |
| `OSAL_ISR_INVALID` | 13 | `microsal::error_code::isr_invalid` |
| `OSAL_BARRIER_SERIAL` | 14 | `microsal::error_code::barrier_serial` (serial participant, not a failure) |
| `OSAL_OWNER_DIED` | 15 | `microsal::error_code::owner_died` (robust mutex acquired, state needs repair) |
| `OSAL_NOT_RECOVERABLE` | 16 | `microsal::error_code::not_recoverable` |
| `OSAL_CANCELLED` | 17 | `microsal::error_code::cancelled` |
| `OSAL_UNKNOWN` | 255 | `microsal::error_code::unknown` |

### Naming convention

C functions use the `osal_c_` prefix (e.g. `osal_c_mutex_create`) to
distinguish them from the low-level backend functions (`osal_mutex_create`),
which have C linkage but take C++ parameter types.

---

## Covered Primitives

| Primitive | C functions |
| --- | --- |
| **Clock** | `osal_c_clock_monotonic_ms`, `_system_ms`, `_ticks`, `_tick_period_us`, `_high_resolution_ns`, `_high_resolution_resolution_ns`, `_high_resolution_supported` |
| **Mutex** | `osal_c_mutex_create`, `_create_with_cfg`, `_create_with_policy`, `_consistent`, `_destroy`, `_lock`, `_try_lock`, `_unlock` |
| **Diagnostics** | `osal_c_diagnostics_read` reads shared resource lifetime gauges, not per-operation counters |
| **Semaphore** | `osal_c_semaphore_create`, `_create_with_cfg`, `_destroy`, `_give`, `_give_isr`, `_take`, `_try_take` |
| **Queue** | `osal_c_queue_create`, `_create_with_cfg`, `_destroy`, `_send`, `_send_isr`, `_receive`, `_receive_isr`, `_peek`, `_count`, `_free` |
| **Mailbox** | No dedicated C handle; use `osal_c_queue_*` with `capacity = 1` |
| **Buffers** | `osal_c_stream_buffer_*` and `osal_c_message_buffer_*`: create, create with config, destroy, send, receive, ISR send/receive, available, free space, reset |
| **Thread** | `osal_c_thread_create`, `_create_with_cfg`, `_join`, `_detach`, `_set_priority`, `_set_affinity`, `_suspend`, `_resume`, `_yield`, `_sleep_ms` |
| **Timer** | `osal_c_timer_create`, `_create_with_cfg`, `_destroy`, `_start`, `_stop`, `_reset`, `_set_period`, `_is_active` |
| **Event Flags** | `osal_c_event_flags_create`, `_destroy`, `_set`, `_clear`, `_get`, `_wait_any`, `_wait_all`, `_set_isr` |
| **Condvar** | `osal_c_condvar_create`, `_destroy`, `_wait`, `_notify_one`, `_notify_all` |
| **Notification** | `osal_c_notification_create`, `_create_with_cfg`, `_destroy`, `_notify`, `_wait`, `_clear`, `_reset`, `_pending`, `_peek` |
| **Work Queue** | `osal_c_work_queue_create`, `_create_with_cfg`, `_destroy`, `_submit`, `_submit_from_isr`, `_flush`, `_cancel_all`, `_pending` |
| **Delayable Work** | `osal_c_delayable_work_create`, `_create_with_cfg`, `_destroy`, `_schedule`, `_reschedule`, `_cancel`, `_flush`, `_scheduled`, `_pending`, `_running` |
| **Memory Pool** | `osal_c_memory_pool_create`, `_create_with_cfg`, `_destroy`, `_allocate`, `_allocate_timed`, `_deallocate`, `_available` |
| **Read-Write Lock** | `osal_c_rwlock_create`, `_destroy`, `_read_lock`, `_read_unlock`, `_write_lock`, `_write_unlock` |

Arguments of type `osal_tick_t` use OSAL ticks, not milliseconds. `OSAL_NO_WAIT` polls;
`OSAL_WAIT_FOREVER` requests an indefinite wait. For task-context queue send,
queue receive and semaphore take on Linux, POSIX, FreeRTOS and Zephyr, an
unsatisfied poll returns `OSAL_WOULD_BLOCK` and finite expiry returns
`OSAL_TIMEOUT`. Linux and POSIX semaphore polls return `OSAL_INVALID_ARGUMENT`
for native `EINVAL` and `OSAL_UNKNOWN` for other unexpected errors.
An unsatisfied notification wait returns `OSAL_TIMEOUT` even for a poll.
ISR entry points require corresponding backend support.

Queue storage must be writable and hold at least `item_size * capacity` bytes.
Stream buffers need `capacity + 1` bytes for the ring. Keep the backing storage
alive until destruction. The `wait_set` and `object_wait_set` interfaces are C++ only.

---

## Notification and Delayable Work in C

- `osal_c_notification_*` implements indexed 32-bit notification slots with
    `OVERWRITE`, `NO_OVERWRITE`, `SET_BITS`, and `INCREMENT` actions.
- `osal_c_delayable_work_*` implements one-shot delayed dispatch onto an
    existing `osal_c_work_queue`.

The helpers use existing primitives and their backend-specific storage:

- `osal_c_notification_create` takes caller-supplied `values[]` and
    `pending[]` arrays.
- `osal_c_delayable_work_create` stores its timer/mutex/dispatch state directly
    inside the handle and targets a caller-managed work queue.
- C delayable work requires a backend that can reclaim a timer after start.
    Creation returns `OSAL_NOT_SUPPORTED` when that lifecycle guarantee is absent.
- On backends whose timer callbacks may run in ISR context, C delayable work
    also requires ISR-safe `osal_c_work_queue_submit_from_isr` support.

Serialize helper destruction with all users. A busy delayed work item must
become idle before teardown can begin. Once child destruction starts, an
error leaves the helper reserved for another destroy attempt. Keep the
handle, queue, callback data and borrowed arrays alive as applicable.
Recreation returns `OSAL_ALREADY_EXISTS` during cleanup. A retry skips children
already released. A failed timer destroy keeps the condition variable and
mutex alive until the timer can be reclaimed.

### C notification example

```c
#include <microsal/osal_c.h>

int main(void)
{
    uint32_t values[2] = {0};
    uint8_t pending[2] = {0};
    osal_notification_handle note = {0};
    if (osal_c_notification_create(&note, values, pending, 2) != OSAL_OK)
        return 1;

    uint32_t out = 0;
    int ok = osal_c_notification_notify(&note, 0x1234U, OSAL_NOTIFICATION_OVERWRITE, 1) == OSAL_OK &&
             osal_c_notification_wait(&note, 1, &out, 0U, UINT32_MAX, OSAL_NO_WAIT) == OSAL_OK &&
             out == 0x1234U;
    return osal_c_notification_destroy(&note) == OSAL_OK && ok ? 0 : 1;
}
```

### C delayable-work example

This Linux/POSIX example uses a backend-managed worker stack. On embedded
targets, supply the stack type, size and alignment required by the backend.
Flush from a separate task and destroy the work item before its queue.

```c
#include <microsal/osal_c.h>

static void delayed_cb(void* arg)
{
    (void)arg;
}

int main(void)
{
    osal_work_queue_handle wq = {0};
    osal_delayable_work_handle work = {0};
    if (osal_c_work_queue_create(&wq, NULL, 0, 8, "c_wq") != OSAL_OK)
        return 1;

    int ok = osal_c_delayable_work_create(&work, &wq, delayed_cb, NULL, "c_dw") == OSAL_OK;
    if (ok) {
        ok = osal_c_delayable_work_schedule(&work, 10) == OSAL_OK &&
             osal_c_delayable_work_flush(&work, OSAL_WAIT_FOREVER) == OSAL_OK;
        if (osal_c_delayable_work_destroy(&work) != OSAL_OK)
            return 1;
    }
    return osal_c_work_queue_destroy(&wq) == OSAL_OK && ok ? 0 : 1;
}
```

---

## Thread-Local Data (C API)

TLS key/value functions:

```c
typedef struct {
        uint8_t key;
        uint8_t valid;
} osal_tls_key_handle;

osal_result_t osal_c_tls_key_create(osal_tls_key_handle* handle);
osal_result_t osal_c_tls_key_destroy(osal_tls_key_handle* handle);
osal_result_t osal_c_tls_set(osal_tls_key_handle* handle, void* value);
void*         osal_c_tls_get(const osal_tls_key_handle* handle);
```

Behavior mirrors the C++ emulation:

- Key acquisition/release with bounded key count.
- Per-thread isolation for stored pointers.
- Safe invalidation on key reuse (generation tracking).
- Calling `osal_c_tls_get` on an invalid key returns `NULL`.
- Calling `osal_c_tls_set` / `osal_c_tls_key_destroy` on an invalid key returns `OSAL_NOT_INITIALIZED`.

### C usage example

```c
osal_tls_key_handle tls = {0};
if (osal_c_tls_key_create(&tls) == OSAL_OK)
{
    int worker_id = 7;
    osal_c_tls_set(&tls, &worker_id);

    int* my_id = (int*)osal_c_tls_get(&tls);
    /* my_id is thread-local; each thread sees its own value */

    osal_c_tls_key_destroy(&tls);
}
```

---

## Config Structs (FLASH-Friendly Creation)

The following primitives accept either positional arguments or an
`osal_*_config` descriptor. Declare descriptors `const` so the linker can
place them in `.rodata` (FLASH):

```c
static const osal_semaphore_config sem_cfg = {
    .initial_count = 0,
    .max_count     = 5
};

osal_semaphore_handle sem = {0};
osal_result_t status = osal_c_semaphore_create_with_cfg(&sem, &sem_cfg);
```

| Config struct | `_create_with_cfg` function |
| --- | --- |
| `osal_mutex_config` | `osal_c_mutex_create_with_cfg` |
| `osal_semaphore_config` | `osal_c_semaphore_create_with_cfg` |
| `osal_queue_config` | `osal_c_queue_create_with_cfg` |
| `osal_thread_config` | `osal_c_thread_create_with_cfg` |
| `osal_timer_config` | `osal_c_timer_create_with_cfg` |
| `osal_work_queue_config` | `osal_c_work_queue_create_with_cfg` |
| `osal_memory_pool_config` | `osal_c_memory_pool_create_with_cfg` |
| `osal_notification_config` | `osal_c_notification_create_with_cfg` |
| `osal_delayable_work_config` | `osal_c_delayable_work_create_with_cfg` |
| `osal_stream_buffer_config` | `osal_c_stream_buffer_create_with_cfg` |
| `osal_message_buffer_config` | `osal_c_message_buffer_create_with_cfg` |

---

## Usage Example (C)

```c
#include <microsal/osal_c.h>

int main(void)
{
    osal_queue_handle q = {0};
    int storage[8];
    if (osal_c_queue_create(&q, storage, sizeof(int), 8) != OSAL_OK)
        return 1;

    const int value = 42;
    int out = 0;
    int ok = osal_c_queue_send(&q, &value, OSAL_NO_WAIT) == OSAL_OK &&
             osal_c_queue_receive(&q, &out, OSAL_NO_WAIT) == OSAL_OK &&
             out == value;
    return osal_c_queue_destroy(&q) == OSAL_OK && ok ? 0 : 1;
}
```

## Build Integration

The C bridge (`src/common/osal_c.cpp`) is compiled automatically as part of
the `microsal` static library. Enable C and C++ in the consuming CMake
project so the linker can resolve the C++ runtime. Use the exported target
to inherit the backend and tick-width definitions:

```cmake
find_package(microsal 1.0.0 CONFIG REQUIRED)
add_executable(my_c_app main.c)
target_link_libraries(my_c_app PRIVATE MicrOSAL::OSAL)
```

For Zephyr builds the bridge source is added to the `zephyr_library_sources`
list automatically.
