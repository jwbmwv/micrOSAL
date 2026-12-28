# MicrOSAL Release Contract

MicrOSAL 1.0.0 defines the first stable API and ABI baseline. The version
identifies the interface; it does not certify a particular device or RTOS.

## Migrating to 2.0.0

- Move NuttX work queue submissions out of interrupt handlers. The adapter
  takes a mutex to track outstanding work. Check `has_isr_work_queue_submit`
  before submitting from an ISR on any backend.
- Use explicit read/write lock operations when callers need to handle errors.
  The guards now require successful acquisition and release.
- Call `close()` explicitly to handle cleanup errors on memory pools, event
  flags, condition variables, barriers, read/write locks, stream buffers and
  message buffers. After partial cleanup, keep storage alive and retry only
  `close()`. A destructor that cannot complete cleanup calls `osal_on_fatal`.
- Update package requests to `find_package(microsal 2.0.0 CONFIG REQUIRED)`
  and rebuild the library and consumers together. The C++ link guard includes
  the major version.

## API and ABI Policy

- **Stable core:** the documented C++20 application interfaces in `include/osal/`,
  the C11 interface in `osal/osal_c.h`, public configuration macros and
  `MicrOSAL::OSAL` are covered. This includes documented ownership, error,
  timeout and ISR rules. Backend entry points with C linkage are not the C API.
- **Optional:** capability-gated operations, standard-library adapters, the
  bus add-on and its forwarding headers follow the same policy where available.
  Check [capabilities](capability_matrix.md) separately from
  [backend support](backend_support.md).
- **Outside the guarantee:** `detail/`, `osal::detail`, native object internals,
  test-only helpers, and explicitly experimental interfaces. No application
  API is designated experimental in 2.0. An advisory CI lane is not an API
  stability designation.
- **Versioning:** `PATCH` fixes preserve the contract; `MINOR` releases may
  add compatible functionality. Removing or renaming public declarations,
  changing required configuration, or incompatibly changing documented
  semantics or layout requires a new `MAJOR`. Deprecations identify a
  replacement in the API reference and release notes; deprecated interfaces
  remain available for the rest of the major series.
- **C++ and C ABI:** binary compatibility applies only to the same target ABI,
  compiler and standard-library ABI, C++ language mode, backend/kernel configuration, and
  ABI-affecting MicrOSAL options. Within that profile, 2.x releases preserve
  public C handle/configuration layouts, C++ public type layouts, and existing
  enum and error-code values. ABI-breaking changes require a new major version.
  The C++ link guards check the major version, backend, tick widths,
  diagnostics mode and effective state, and (for message buffers) length type.
  They cannot check every option or protect pure-C translation units.
  Compile the library and all consumers with matching settings, including
  `FreeRTOSConfig.h` or Zephyr Kconfig (`CONFIG_SMP` affects delayed-work storage).
- **Recorded baseline:** Linux x86-64 CI compares public C layouts and
  enumerations plus representative C++20 type layouts against a checked-in
  1.0.0 snapshot. This is a regression sentinel for that profile, not a
  substitute for testing ABI compatibility on each supported target ABI.
- **CMake packages:** a minimum version request accepts an equal or newer
  version in the same major series. Package selection does not establish
  target or configuration compatibility.

## Release Criteria

Do not tag 2.0.0 until each item has auditable evidence:

1. **Common conformance:** run the same portable-core contract tests on Linux,
   POSIX, FreeRTOS, and Zephyr. Backend-specific or unsupported behavior must
   be capability-gated and tested separately. See [shared conformance](TestCoverage.md).
2. **Backend support:** publish the intended support tiers separately from
   validation evidence. Record exact SDK, toolchain, configuration, runner,
   and result for each release gate. Hosted POSIX profiles and compile-only
   target checks are not native-target runtime validation.
3. **Target qualification:** validate FreeRTOS and Zephyr on named physical
   Cortex-M boards, including relevant task/ISR behavior, resource exhaustion
   and recovery, and SMP behavior where claimed. Record measured RAM/flash and
   execution costs for representative configurations. Simulator results and
   compiler-derived size estimates are not hardware measurements.
4. **Review and release record:** every release-bound change, including
   AI-assisted code and generated documentation, has an identified human
   reviewer and recorded validation evidence in its pull request. Disclosure
   alone is not technical review.

See the [backend support matrix](backend_support.md) and
[test coverage record](TestCoverage.md) for evidence and limitations.

The release version is declared in all of the following locations, which must
remain synchronized:

- `include/osal/version.hpp` for the public compile-time API
- `CMakeLists.txt` for CMake package metadata
- `Doxyfile` for generated API documentation

Standalone CMake configuration checks these declarations automatically and
rejects mismatches or malformed versions. Changes to the header or Doxyfile
also trigger reconfiguration on the next build. To check without compiling:

```bash
cmake -P cmake/check_version.cmake
```

## Unchecked failures and fatal hooks

Unchecked void operations report failures
through `osal::detail::osal_on_unchecked_failure(operation, error_code)`.
The default hook asserts in debug builds and does nothing in release builds.
Integrators may provide a strong replacement; it must be safe in the calling
context, including ISR context for `semaphore::isr_give()`. On toolchains
without weak-symbol support, define `OSAL_CFG_CUSTOM_FAILURE_HOOKS=1` when
building MicrOSAL and provide both hook definitions. Define
`OSAL_CFG_WARN_UNCHECKED=1` to deprecate the void forms and direct callers to
checked alternatives (`checked_lock`, `checked_unlock`, `checked_give`,
`checked_isr_give`, `checked_take`, `checked_wait`,
`checked_notify_one`, and `checked_notify_all`). Internal adapters remain
warning-free and retain unchecked-failure reporting.

The predicate overload of `condvar::wait()` reports each backend wait
error and, if the hook returns, continues until the predicate is true.
`checked_wait(mutex, predicate)` instead returns the first backend error.

Unrecoverable destructor failures call `osal::detail::osal_on_fatal(reason)`.
Its default implementation aborts, and the caller still aborts if an override
returns. Integrators can use the hook to record fatal context.

## Shared emulation recovery

These guarantees apply when the selected backend uses the corresponding
shared implementation. Native implementations can have different restrictions.

- A failed event guard acquisition leaves the bits unchanged. A failed
  notification after setting bits leaves those bits published. Other waiters
  may already have consumed them. Repeat the set only if reposting is safe.
  A waiter that cannot reacquire the guard retires its slot without consuming
  bits. Finite waits include reacquisition in the original budget.
- A nonblocking pool allocation acquires the guard before taking a permit.
  Timed allocation retries a failed permit restoration once. After two failed
  posts, the pool holds the permit in a separate atomic counter. Each
  allocator checks that counter before sleeping. Even a `WAIT_FOREVER`
  request waits at most `OSAL_EMULATED_MPOOL_MAX_PROBE_TICKS` per semaphore
  call (16 ticks by default), so a blocked allocator
  can recover the permit without another post. Finite waits share one budget
  with guard acquisition. At expiry the last check is nonblocking. Scheduling
  and competing allocators can still delay acquisition. A failed deallocation
  post leaves the block with the caller.
- Failed condition notifications leave unsignalled waiters eligible for a
  later notification. A failed last-reader or writer broadcast preserves
  lock ownership. Retry the unlock. A failed final barrier broadcast withdraws
  that arrival and keeps the current generation open.
- Once cancellation retires work covered by a flush, the worker queue must
  notify its waiters. The shared emulation and pthread implementations use
  the synchronization recovery policy below for completion and cancellation
  broadcasts. They never replay cancelled callbacks to retry notification.
  A failed pending-count query returns zero, which cannot establish quiescence.
- Stream and message buffer transfers commit before notification. A full
  binary wake semaphore coalesces notifications. Other post errors reach the
  unchecked failure hook. Replaying an already committed send can duplicate
  data. A failed receive wait returns zero and a failed send wait returns
  the backend error.
- Failed cleanup during construction reaches the unchecked failure hook.

### Platform recovery for synchronization failures

Mandatory condition variable relocks and worker waits, guard acquisitions
and flush broadcasts retry once on `timeout`, `would_block` or
`out_of_resources`. A failed unlock is never repeated because ownership may
already have changed. An `owner_died` result also precludes a retry.

When the implementation cannot safely continue, it calls
`osal_on_sync_failure` with a static operation description and the backend
error code. This includes failed internal releases in the C notification
and delayed work adapters. A platform can supply a strong definition with
this signature.

```cpp
extern "C" void osal_on_sync_failure(const char* operation, osal::error_code code) noexcept;
```

Transfer control to a supervisor that can isolate the affected subsystem
or reset the device. The handler must not return to the failed operation.
Other locks may still be held. Avoid taking locks or using the affected
primitives from the handler. Stopping one task alone can strand its peers.

With no override, or if the override returns, the existing fatal policy
runs. On platforms without weak symbols or when building with
`OSAL_CFG_CUSTOM_FAILURE_HOOKS=1`, define `OSAL_CUSTOM_SYNC_FAILURE_HOOK`
while compiling MicrOSAL to omit just the default synchronization hook.
The two existing custom failure hooks alone remain sufficient for the
default behavior.

## Capability and header boundaries

Queue item limits are compile-time constraints: CMSIS-RTOS v1 supports items up
to 32 bits; ThreadX and PX5 support items up to 16 32-bit words. Other backends
do not add a queue item-size limit. The current capability values are published
in [`capability_matrix.md`](capability_matrix.md) and checked by
`python3 scripts/capability_matrix.py --check`.

The `osal.hpp` umbrella omits `irq_mask_guard.hpp`; include that header
explicitly when using the optional guard. Its default implementation calls
out-of-line backend hooks and does not include RTOS SDK headers. Custom
bare-metal `OSAL_BM_IRQ_LOCK`/`OSAL_BM_IRQ_UNLOCK` hooks are always invoked inline
so application-only BSP definitions remain effective. Define
`OSAL_CFG_INLINE_IRQ_GUARD=1` to select inline calls for the other paths;
that mode requires the relevant backend SDK headers at the include site.

## Language and Configuration

- Building the library requires C++20. C callers can use the [C11 bridge](c_api.md).
- Standalone CMake defaults to C++20 and preserves an explicit
  `CMAKE_CXX_STANDARD=23` or `26`. The selected mode must be supported by CMake,
  the compiler, and the target SDK. Standards older than C++20 are rejected.
- A build selects exactly one `OSAL_BACKEND` implementation. Backend dispatch,
  capability checks, and fixed-storage constraints are resolved at compile
  time; unsupported backends are not linked into the selected build.
- MicrOSAL has no virtual dispatch, does not require RTTI, and reports runtime
  failures through `osal::result` rather than exceptions.
- Allocation behavior is backend-dependent. Static-pool backends are designed
  for allocation-free use, while POSIX-family backends may use small
  heap-backed control objects. Applications with a process-wide allocation ban
  must enforce that policy in their compiler and runtime configuration.

## Optional C++ Features

Availability follows feature-test macros from the selected standard library,
not just the compiler version or language flag. No additional backend ABI hooks
are introduced. Zephyr applications must also select a language mode supported
by their Zephyr configuration and toolchain.

| Facility | Availability | Contract |
| --- | --- | --- |
| `result::and_then`, `transform`, `or_else` | C++20 baseline | Status-only callbacks must return `osal::result`; `transform` is a synonym for `and_then`, not a value transformation |
| `result::to_expected`, queue receive adapters, pool allocation adapter, `object_wait_set::wait_expected` | `__cpp_lib_expected >= 202202L` | Return `std::expected<value_type, error_code>`; `to_expected` has `void` value type |
| Standard expected `and_then`, `or_else`, `transform` | `__cpp_lib_expected >= 202211L` | Standard monadic operations on the returned expected object |
| `detail::to_underlying` | `__cpp_lib_to_underlying >= 202102L` | Uses the standard utility when available, otherwise an underlying-type cast |
| Native bounded-container storage | `__cpp_lib_inplace_vector >= 202406L` | Uses `std::inplace_vector` behind a checked wrapper; otherwise uses inline `std::array` storage |
| `OSAL_ASSUME` | Supported `assume` attribute or compiler builtin | An internal invariant hint, which may also be active in C++20 |
| `OSAL_UNREACHABLE` | `__cpp_lib_unreachable >= 202202L` or compiler builtin | Only valid for genuinely unreachable control flow; builtin fallbacks may also be active in C++20 |

`result::and_then` calls its nullary callback only on success and preserves the
original error otherwise. `or_else` passes an `error_code` to its handler only on
failure. These status helpers are conditionally `noexcept` according to the
callback; they do not catch callback exceptions. Use `to_expected()` when a
callback returns a value or another expected object:

```cpp
#include <osal/queue.hpp>

#if defined(__cpp_lib_expected) && __cpp_lib_expected >= 202211L
std::expected<int, osal::error_code> receive_after(osal::result status,
                                                 osal::queue<int, 8>& queue) noexcept
{
    return status.to_expected().and_then([&queue]() noexcept {
        return queue.try_receive_expected();
    });
}
#endif
```

Check an expected object with `has_value()` or its boolean conversion before
dereferencing it; call `error()` only on failure. `value()` on an error throws
`std::bad_expected_access` in exception-enabled applications and is not a
recoverable error path in an exception-disabled build. Disabling exceptions
does not change standard-library failure semantics.

The adapter-specific contracts are:

- `queue::receive_expected()` waits indefinitely; `try_receive_expected()` does
  not block. Both preserve backend errors, including `not_initialized`, rather
  than replacing all failures with `would_block`. Their message type must have
  non-throwing default and move construction in addition to `queue_element`.
  Output-parameter receive APIs do not require default or move construction.
- `memory_pool::allocate_expected()` returns `not_initialized` for an invalid
  pool and `out_of_resources` when a valid pool returns no block. The backend's
  pointer-returning allocation ABI cannot distinguish more specific failures.
- `object_wait_set::wait_expected<MaxReady>()` requires `MaxReady > 0`. It uses
  capacity-sized result storage directly and has the timeout, truncation, and
  probe side effects of `wait()`. In particular, all registered probes are
  examined even when fewer identifiers fit; clearing probes can consume state
  for identifiers omitted by truncation.
- The bounded wrapper supports trivial, non-throwing snapshot values. `full()`,
  boolean `push_back()`, and boolean `resize()` have the same contract in both
  implementations: exceeding capacity returns `false` without changing state.
  Native insertion uses `try_push_back()`, including library revisions that
  return either a pointer or an optional reference. Both implementations
  reserve storage for the full capacity; neither allocates from the heap. The
  fallback initializes all slots, while native observer snapshots can avoid
  constructing unused slots. The value-wait adapter activates its full output
  capacity before probing. No stack-size, code-size, or latency improvement is
  guaranteed without measurements on the selected target.
- Optimizer hints do not validate input. Null caller handles and invalid public
  enum values must retain their documented error paths; assumptions belong only
  after validation or on proven internal invariants.

`osal::error_code` uses a fixed 32-bit representation; existing numeric values
are part of the API and new values are appended. Optional methods remain
feature-gated header additions; status callbacks returning other types are
deliberately rejected. Do not mix language modes or standard-library feature
configurations across translation units that use these C++ definitions. A
passing C++20 build does not validate feature-gated C++23 or native C++26 code.

Doxygen's preprocessing profile includes optional expected declarations in the
API reference; this does not enable them in a C++20 build. CI builds and tests
the hosted Linux suite in C++20 and C++23 modes. The C++23 job sets
`OSAL_REQUIRE_STD_EXPECTED=ON`: configuration fails unless the selected
compiler/standard-library combination supplies `__cpp_lib_expected >= 202202L`
and can compile `std::expected`. The probe is rerun on reconfiguration so a
previous success cannot hide changed language/library flags. The option
defaults off, preserving C++20 and fallback builds; it does not require the
newer `202211L` monadic expected operations.
An advisory, non-blocking C++26
job uses GCC 16 and requires `__cpp_lib_inplace_vector >= 202406L` before building
and testing, so a passing fallback build cannot masquerade as native-container
validation. Toolchain, feature-probe, build, and test failures in that job do
not fail CI. Adding this job is not itself a recorded successful C++26 run.

## Capability, Thread, and ISR Use

- Native-only and optional facilities are exposed through capability traits and
  `is_supported` helpers. Applications must branch on those capabilities or
  use the matching `require_support()` helper when a build-time requirement is
  intended.
- Public primitives are not generally safe for unsynchronized concurrent
  mutation. Applications must establish object ownership or use MicrOSAL
  synchronization primitives around shared state.
- ISR use is limited to the explicitly documented ISR-safe APIs and to
  backends that advertise the corresponding capability. Keep ISR work bounded
  and defer blocking or policy work to task context.
- Production bare-metal integrations must drive
  `osal_baremetal_tick()` or `osal_baremetal_tick_with_timers()` from the
  target timer interrupt path. The hosted self-tick helper exists only for the
  CTest suite.

## Core Behavioral Contracts

- OSAL monotonic clocks and deadlines require an unadjusted native time source.
  Native counter resets or adjustments (such as `tx_time_set()` or
  `OSTimeSet()`) are unsupported. Narrow-counter backends also require the
  periodic reads documented in [backend integration](backend_integration.md).
- Tick-to-millisecond conversion saturates at `milliseconds::max()`; duration
  conversion reserves `WAIT_FOREVER` and saturates at the longest finite tick count.
- Queues use value-copy semantics: a successful send stores a copy of the
  payload, not the caller's pointer. Ports must not round native word sizes past
  caller storage or mutate a queue when reporting unsupported peek.
- Semaphores must enforce `max_count`, including binary limits;
  `checked_give()` returns `overflow` when full. Zephyr tracks OSAL permits
  separately because native `k_sem_give()` silently saturates. FreeRTOS uses
  native bounded semaphores.
- Finite timeout arguments at the backend ABI are OSAL ticks. Native absolute
  timeout APIs must receive a deadline using the clock required by that API.
  On Linux, POSIX, FreeRTOS and Zephyr, an unsatisfied task-context queue
  send/receive or semaphore take returns `would_block` for `NO_WAIT` and
  `timeout` on finite expiry. Boolean wrappers return `false` in both cases.
- Event waits return only matched bits before clearing, or zero on failure.
  Empty masks are invalid. Unsatisfied polls return `would_block`; finite
  expiry returns `timeout`. Use `EVENT_BITS_MASK` for the usable bits.
- Single-producer/single-consumer stream writes commit all bytes or none.
  Reads below the trigger return no bytes. The [design guide](design.md)
  describes event repost and ISR semantics, stream storage and blocking-write constraints.
- Production bare-metal thread creation returns `not_supported`. Check
  `thread::is_supported` or use `thread::require_support()`. The hosted
  separate-stack scheduler is for tests only.
- Keep callback, thread, and work-item storage alive while native users remain.
- Delayed-work cancellation and rescheduling propagate timer-stop failures and
  retain the arm on failure. An expiry from a previous arm cannot consume a
  replacement before its deadline. Dispatch errors are published before idle,
  so a completed `flush()` observes the failure. The C helper checks deadlines
  in native OSAL ticks, preserving sub-millisecond delays and tick-counter
  wraparound without rounding its expiry guard to milliseconds.
- C++ delayed-work close first reclaims the timer, then cancels an outstanding
  arm and drains this item's queued/running callback. It requires quiesced public
  callers and a live, draining target queue; never call from that worker or cancel
  its queued thunk externally. Its timeout bounds draining, not backend timer
  destruction. A failed timer close retains ownership. After timer reclamation,
  `valid()` is false even if draining times out: retain the object and callback
  argument and retry close. Deferred dispatch errors are returned once.
  Destruction waits indefinitely for normal completion but aborts if cleanup
  remains unsafe. A deferred dispatch error after safe reclamation is not fatal;
  observe it through checked close/flush. Backends that cannot reclaim started
  timers do not support `delayable_work`.
- Pub/sub subscription fails when backing resources did not initialize.
  Unsubscribe returns `false` while a blocking receive holds that slot;
  callers must let receivers finish before releasing the subscription.
- `has_native_memory_pool` describes the implemented allocator, not merely an
  API present in the kernel SDK. ThreadX, PX5, VxWorks, Micrium, ChibiOS, and
  embOS currently use shared emulation. Zephyr's system-clock query returns
  uptime and does not advertise a wall clock.

## Portable Extensions

### Ownership and routing

Queue-based pub/sub copies values through `publish()`. Genuine zero-copy is a
separate bounded owned-loan transport: a producer exclusively
owns writable pool storage until publication; subscribers receive immutable
loans referring to that same payload. The pool and transport must outlive every
outstanding loan. A slow subscriber can exhaust the pool; exhaustion and
delivery drops are observable, not reasons to overwrite borrowed data.

Typed topic registries provide bounded, allocation-free routing. Registered
topics are borrowed, not owned. Unregister before destroying a topic, and check
the unregister result when a dispatch is in flight. Native routing/zero-copy
traits describe actual backend-native implementations, not portable
compositions or mock behavior. See [premium pub/sub](bus/premium_pubsub.md).

### Cancellation and multi-object wakeups

Caller-owned stop sources and borrowed tokens provide cooperative cancellation,
not forced task deletion. Sources must outlive all tokens, registered callbacks
and concurrent operations. Registrations are bounded; registration errors must
be checked. Cancellation callbacks execute synchronously in requesting task
context and may not block on the requester or destroy an in-flight registration.
Cancellation is currently a C++ API. Check source `initialization_status()` and
use `request_stop(bool& first_request)` to distinguish repeated requests from
synchronization failures. Callback registrations expose checked `close()`;
retain the callback, source and argument when close fails. Metadata uses a
native mutex, requesting priority inheritance where supported, and completion
uses condition-variable broadcast rather than task-context spin acquisition.
Source status retains synchronization failures. Stop-callback destruction
aborts on a returned cleanup error rather than retrying indefinitely. It still
waits for normal callback completion; a callback that never returns, or a backend
operation that never returns, can block indefinitely. Faults can also prevent
waking an indefinite wait.

`wait_signal` and the signal-taking `object_wait_set` overload use a native semaphore
wakeup. This is **explicit opt-in**: every producer must mutate observed state
and then notify the supplied signal. Unmodified C/backend producers do not
automatically subscribe. One concurrent consumer is allowed per signal.
Readiness predicates must be nonblocking and noexcept. Bare-metal semaphore
waits spin, so `wait_signal::is_supported`
is false on that backend, including its hosted test scheduler; use polling there.
Thread-only cancellation and independently gated ISR
notification must not be confused; see [design](design.md).

### Checked lifecycle and mutex policies

Mutex, semaphore, queue, timer, work queue and thread wrappers expose
`initialization_status()`. Checked operations expose backend errors. Explicit `close()`
is idempotent and preserves a valid handle on failure. Work shutdown and thread
join/detach are cooperative lifecycle boundaries; destruction does not force
thread termination or guarantee successful shutdown. Close/check results before
destroying wrappers when backend lifecycle restrictions can apply.

The C++ wrappers `memory_pool`, `event_flags`, `condvar`, `barrier`, `rwlock`,
`stream_buffer` and `message_buffer` expose checked `close()` without adding
data members or changing C handles. Quiesce all users and return any pool
blocks before closing. An empty wrapper returns success. After a failure,
`valid()` indicates retained ownership only. Some children can already be
gone. Keep backing storage alive and retry only `close()`. If destruction
still fails, these seven wrappers invoke `osal_on_fatal`. This changes the
previous silent cleanup behavior. Applications that need to handle errors
must call `close()` before scope exit. Delayed work and stop callbacks also
have the fail-fast destructor policies described above.

`rwlock::read_guard` and `rwlock::write_guard` require successful acquisition
before the protected scope begins. They release exactly once. Mandatory
failures follow the synchronization recovery policy. Use the explicit lock
and unlock methods to handle returned errors locally.

For pthread and shared emulated work queues, successful shutdown includes
completion of all accepted, uncancelled callbacks and worker join. Quiesce
producers and other queue users first. A failed join leaves the queue stopped
and owned for retry. CMSIS-RTOS v1 and ChibiOS without wait-exit support
reject work-queue creation with `not_supported`. See the
[threading model](threading_model.md#joining-and-shutdown) for ownership rules.

`mutex::checked_lock_guard` owns a lock only after successful acquisition or
`owner_died`. A robust mutex returning `owner_died` is **already acquired**:
repair state and call `consistent()` before unlocking; otherwise subsequent
locks return `not_recoverable`. Boolean and unchecked guard APIs must not
be used for robust recovery.

Explicit mutex protocol/robustness requests are never silently substituted:

| Backend | Explicit policy selection |
| --- | --- |
| Linux / POSIX | None, inheritance, ceiling through native pthread attributes; robust recovery on Linux hosts |
| FreeRTOS / Zephyr | Inheritance, using their inheriting native mutexes |
| Other ports | Native default; explicit unsupported policies fail with `not_supported` |

`supports_protocol()` and `supports_robustness` describe implemented API paths,
not a guarantee that a host accepts a policy combination. Ceiling priorities
are native scheduler priorities; creation/acquisition may fail due to invalid
priorities, host limitations or privileges. Existing priority-inheritance
capabilities describe kernel availability, not that every default host mutex
was configured for inheritance.

Changing a timer period preserves inactive state and one-shot/periodic mode.
An active timer begins a new interval using the new period; changing an inactive
timer requires a later `start()` or `reset()` to arm it.
Unsupported period changes fail without modifying configuration. A callback
already in flight may complete; changing a period is not a callback fence.
`timer::can_reclaim_after_start` exposes the compile-time reclamation boundary:
false means a timer must not be started if later reclamation is required.
True still requires backend-specific context/quiescence conditions and checking
the `close()` result.
Zephyr UP timer reclamation runs in task context with interrupts masked.
On SMP, thread context may reclaim never-started timers only. ISR destruction
and SMP destruction after start return `not_supported` and retain ownership:
`k_timer_stop` cannot fence a callback already dispatched on another CPU.
`delayable_work::is_supported` requires timer support, reclamation after start
and safe submission from the timer callback context. On unsupported profiles
(including Zephyr SMP and PX5), the C++ helper stays invalid without
allocating a timer. Scheduling returns `not_initialized`, `close()` returns
`not_supported`, and C helper creation returns `OSAL_NOT_SUPPORTED`.

### Operational diagnostics

`diagnostic_snapshot` / `diagnostic_counters` provide allocation-free 32-bit
counters and independently sampled gauges. Global resource snapshots cover
owning C/C++ frontend handles and the instrumented shared emulated memory/work
control pools. They track resource lifetime gauges; OSAL operations do not
update global attempt, success, failure, contention or drop counters. Instance
queue, semaphore and work-queue statistics record task-context operations;
queue/work-queue snapshots also record failures, drops and observed backlog.
Loan transports expose their own pool and delivery statistics. Capacity zero
means unknown/unbounded, not an empty kernel pool. These are instrumentation
scopes, not an inventory of every native SDK allocation.

Snapshots are approximate under concurrency; counters wrap modulo 2^32. They
are not transactionally consistent, resettable performance traces or hardware
latency guarantees. Counter updates with retry loops are thread-context only:
ISR operation paths intentionally do not record these statistics. Shared pool
high-water marks measure occupied control slots. Queue/work backlog is an
observation, not a guarantee that a worker has remained idle since the snapshot.
`osal_c_diagnostics_read` exposes the same global resource snapshots to C.
Standalone CMake selects the mode with `OSAL_DIAGNOSTICS=AUTO|ON|OFF`, default
`OFF`; Zephyr exposes the equivalent Kconfig choice, also defaulting to `OFF`.
Both export the mode as `OSAL_CFG_DIAGNOSTICS`. Builds that compile MicrOSAL
sources directly set that macro themselves: undefined or `0` is off, `1` is on
and `2` is automatic. `AUTO` enables counters only when uint32 atomics are
always lock-free.
Explicit `ON` is rejected at compile time on targets without that property.
`OFF` returns zero snapshots from C++ diagnostic objects and `not_supported`
from the C read API, while invalid C arguments still return `invalid_argument`.
The diagnostics mode also affects the layout of C++ objects with per-instance
counters. Keep the setting consistent across the library and its consumers;
the build exports the setting and the ABI guard rejects mismatches.

### Native-port limitations

- Zephyr, ThreadX, PX5, Micrium, and embOS reject thread detach with
  `not_supported`, keeping the live handle available for join.
- Zephyr rejects work-queue flush/destruction from ISR context or the queue's
  own worker with `not_supported`; perform lifecycle operations from an
  independent task.
- ThreadX, PX5, Micrium, and embOS queue peek returns `not_supported` without
  removing a message. ThreadX/PX5 queues reserve 256 native words per slot by default.
  The [queue pool limits](memory_measurements.md#threadx-and-px5-queue-storage)
  can be reduced at build time. Queues
  accept at most 16 native words per item; configurations exceeding either
  bound fail explicitly.
- embOS `wait_all` registers a private manual-reset event on each blocked
  caller's stack. Each post checks one snapshot against the registered masks
  before a competing clear can run. All matching waiters retain the result.
  Disjoint partial snapshots cannot satisfy a wait. Posting from a task or
  ISR scans the blocked `wait_all` callers on that group with interrupts
  masked. Budget for the maximum number of simultaneous waiters. Clearing
  on exit is a separate operation.
- embOS task notifications reserve one task-event bit on each micrOSAL thread
  (`OSAL_EMBOS_NOTIFY_EVENT`, default the top `OS_TASKEVENT` bit); do not use
  that bit for application task events on those threads. Tasks not created by
  micrOSAL cannot be notified (`invalid_argument`) or wait (`not_supported`).
  Value semantics match FreeRTOS (overwrite; every post wakes).
- embOS sleeps and finite waits retain the full requested duration by splitting
  intervals larger than the signed native `OS_TIME` limit into chunks.
- Micrium/embOS queue waits and ChibiOS event waits poll once per native tick.
  Their byte-copy critical sections must be included in target interrupt
  latency budgeting; these are not hardware latency guarantees.
- CMSIS-RTOS v1 queue count/free snapshots include in-flight send reservations.
- ChibiOS priority changes support only the current thread; changing another
  thread's priority returns `not_supported`.
- ThreadX requires kernel timer-thread dispatch. Each callback pins a unique
  generation of its slot. A concurrent close returns `would_block` while the
  callback runs. Retain ownership and retry after it returns. The adapter
  retires a slot before its generation can wrap. Delayed dispatch from the
  timer thread uses a nonblocking mutex attempt and can report `would_block`.
- NuttX uses synchronous LPWORK cancellation before releasing a timer slot.
  Stop or close during a running callback returns `would_block`. Stopped
  timers support restart and period changes. Active period changes return
  `not_supported`. Work queue submission requires task context.
- PX5, Micrium, ChibiOS, embOS, VxWorks, CMSIS-RTOS v1 and v2
  timer destruction returns `not_supported` after **any start attempt**, even
  after stopping or callback completion. The handle and pool slot are retained
  permanently because callback quiescence has not been verified against those
  SDKs. Keep the wrapper and callback context alive; use application-lifetime
  timers or avoid starting them when reclamation is required. This is a safety
  restriction, not a reusable native lifecycle implementation.
- CMSIS-RTOS v1 join returns `not_supported` without terminating the thread or
  surrendering its handle. CMSIS-RTOS v2 lifecycle failures retain ownership.
- Micrium period changes are supported only before the first timer start
  attempt. ChibiOS, embOS and VxWorks support stopped period changes,
  reject active changes, and reject restart after the first start attempt.
  CMSIS-RTOS v1 rejects active period changes but stores stopped changes for a
  subsequent start. ThreadX, PX5, CMSIS-RTOS v2 and QNX support active changes
  that begin a fresh interval. Unsupported changes preserve configuration.
- FreeRTOS timer destruction and period changes require a running scheduler
  and an independent task, not the timer daemon. Configure
  `INCLUDE_xTimerPendFunctionCall=1` and `INCLUDE_xTaskGetSchedulerState=1`;
  missing settings produce an explicit compile-time error.
- QNX timers use an owned watcher whose exit is joined before reclaiming timer
  storage. Periodic callbacks are serialized and fixed-delay: the next period
  begins after the previous callback completes.

Native SDK-dependent paths require SDK compilation and target verification.
Passing the portable queue contract tests on Linux is not evidence that each
native adapter was built or that SMP/ISR/callback quiescence is certified.
Configured semaphore-maximum enforcement remains a native-port conformance
requirement. Native adapters enforce the configured maximum through
native ceiling operations or bounded bookkeeping; the SDK-dependent changes
are not certified by hosted tests. PX5 bookkeeping retries are bounded and may
return `would_block` under contention without giving a semaphore token.
Semaphore control/metadata defaults are 16 for `OSAL_TX_MAX_SEMS`,
`OSAL_PX5_MAX_SEMS`, `OSAL_UC_MAX_SEMS`, `OSAL_CH_MAX_SEMS`,
`OSAL_EMBOS_MAX_SEMS`, `OSAL_CMSIS1_MAX_SEMS`, and `OSAL_CMSIS2_MAX_SEMS`;
`OSAL_VX_MAX_SEMS` and `OSAL_NX_MAX_SEMS` default to 64. QNX uses host-managed
allocations rather than a fixed metadata limit. Exhaustion is reported instead
of discarding the ceiling contract.

## Release Verification

Follow the [pre-merge checklist](CI_PREMERGE_CHECKLIST.md) and
[backend test instructions](TestCoverage.md). Apply the
[integration requirements](backend_integration.md) to each board profile
and record the evidence listed in the release criteria above.
