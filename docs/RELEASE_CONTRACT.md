# MicrOSAL Release Contract

This document defines the support boundary for MicrOSAL `0.3.0`.

## Upgrading to 0.3.0

The C signatures and public C handle layouts are unchanged from `0.2.1`.
The C++ `osal::delayable_work` member layout changes: its timer storage is now
selected at compile time, with no backing timer on unsupported backends.
Rebuild MicrOSAL and all C++ consumers together; do not mix `0.2.x` and `0.3.0`
C++ objects or depend on the helper's binary layout. The 0.3 CMake package
rejects a `0.2` version request.

- **Delayed-work capability:** `delayable_work_backend` and
  `osal::delayable_work::is_supported` now also require
  `capabilities<Backend>::can_reclaim_after_start`. Existing timer support and
  safe timer-to-work-queue handoff requirements still apply. In particular,
  Zephyr with `CONFIG_SMP=y` and ThreadX do not support this helper.
- **Unsupported construction:** a delayed-work item stays invalid without
  creating a timer; `schedule()` returns `not_initialized` and `close()` returns
  `not_supported`. Use `is_supported` for compile-time branching or
  `require_support()` to reject unsupported configurations at build time.
  Applications that previously used delayed work on a non-reclaiming backend
  must choose a supported configuration or redesign ownership around that
  backend's timer-lifetime contract.
- **Configuration consistency:** compile the library and consumers with the
  same backend and kernel configuration, including Zephyr's `CONFIG_SMP`,
  because it affects both capability checks and the C++ helper layout.
  No new backend ABI hooks are introduced.

## Upgrading to 0.2.1

These historical notes describe the upgrade from `0.2.0` to `0.2.1`.
The C signatures and public handle layouts were unchanged. Rebuild the library
and consumers together for the updated inline behavior and capability checks;
the additional `0.3.0` migration requirements above also apply.

- **C and C++ event waits:** successful waits return only requested bits that
  matched, before clearing. A failed wait writes zero to a supplied output.
  Use `get()` for a separate group snapshot. An empty mask is invalid; an
  unsatisfied poll returns `would_block`, a finite expiry returns `timeout`.
  Flags represent levels, not counts. Zephyr 4.3+ consumes matches under the
  kernel lock; earlier versions wait then clear, so a concurrent repost of the
  same bit can be coalesced. Use a queue when every occurrence matters.
- **FreeRTOS events:** use `osal::EVENT_BITS_MASK`, not `UINT32_MAX`, to
  address all usable bits. For 16/32/64-bit native ticks the low 8/24/32 bits
  are available. Reserved masks return `invalid_argument`. ISR success means
  queued for the timer task, not delivered; a full command queue returns
  `out_of_resources`. Keep the group alive until deferred updates complete.
- **Configuration:** expose the same `FreeRTOSConfig.h` to every consumer.
  SDK-free header probes cannot infer optional kernel features. Dynamic
  priority changes require `INCLUDE_vTaskPrioritySet=1`. Zephyr cycle counter,
  runtime statistics and stack protection traits reflect the configured kernel.
- **SPSC streams:** all send variants commit all bytes or none. All receive
  variants return no data below the trigger level. With a trigger above one,
  limit blocking writes to `capacity - trigger + 1` bytes to guarantee they
  fit while the reader is waiting. C callers supply `capacity + 1` bytes for
  the lifetime of the stream, including dynamic FreeRTOS builds.
- **FreeRTOS resources:** streams now use the shared ring, not native streams.
  Each consumes one control slot (`OSAL_FREERTOS_MAX_STREAM_BUFFERS`, default
  8 in both allocation modes, overridden by `OSAL_EMULATED_STREAM_BUFFER_POOL_SIZE`)
  and two binary semaphores. Budget those alongside other users of the static
  semaphore pool (`OSAL_FREERTOS_MAX_SEMAPHORES`, default 16). Dynamic mode
  allocates the semaphores through FreeRTOS. Message buffers remain native.
  FreeRTOS and Zephyr interrupt use requires `has_isr_stream_buffer`, including
  always-lock-free `std::atomic<std::size_t>` indices.

## Readiness Criteria for 1.0

The project will not describe a release as 1.0-ready until all of these are
published and auditable:

1. **API/ABI stability policy:** define which public headers and symbols are
   covered, how incompatible changes are versioned, and what migration window
   applies. The current ABI guard and release-specific contracts are useful
   mechanisms, but are not by themselves a long-term stability policy.
2. **Backend evidence levels:** keep implementation/documentation status
   distinct from build, hosted simulation, real-SDK simulation, and physical
   hardware validation. Promote a backend to a stronger claim only when its
   exact SDK/toolchain/runner configuration and passing results are recorded.
   Hosted POSIX profiles for RTEMS/INTEGRITY and compile-only target checks are
   not real-target runtime validation.
3. **Human review record:** every release-bound change, including AI-assisted
   code and generated documentation, must have an identified human reviewer
   recorded in its pull request along with the validation evidence reviewed.
   AI generation disclosure is not a substitute for technical review.

These are release criteria, not assertions that every backend is currently
validated or that every prior change has a reviewer record.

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

Version `0.2.0` changes the C++ ABI and adds configurable diagnostics and
link-time configuration guards. Rebuild the library and all C++ consumers
together; consumers compiled with a different backend, tick width, native tick
width, diagnostics mode, or message-buffer length type fail to link. Diagnostics
default to `AUTO`, enabling counters only when `std::atomic<std::uint32_t>` is
always lock-free. `ON` requires lock-free atomics, while `OFF` removes counter
storage and makes the C diagnostics read API return `OSAL_NOT_SUPPORTED`.

Version `0.1.2` added checked `delayable_work::close(timeout)` and hardened
destructor failure handling. Delayed-work and stop-callback destructors now
invoke the fatal failure hook when checked cleanup cannot establish safe
lifetime; its default implementation calls `std::abort()`. Use explicit close
and retain object/context storage on failure when recovery is required.

### Unchecked failures and fatal hooks

Legacy void operations remain source-compatible, but failures are reported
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

The legacy predicate overload of `condvar::wait()` reports each backend wait
error and, if the hook returns, continues until the predicate is true.
`checked_wait(mutex, predicate)` instead returns the first backend error.

Unrecoverable destructor failures call `osal::detail::osal_on_fatal(reason)`.
Its default implementation aborts, and the caller still aborts if an override
returns. This preserves the existing fail-fast behavior while allowing
integrators to record fatal context.

### Capability and header boundaries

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

- The public API requires C++20.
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
  The existing output-parameter receive APIs keep their original requirements.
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

The `osal::result` representation and existing error-code numbers are unchanged.
New error codes are appended for robust ownership and cancellation (15--17).
The optional methods are header-level additions; status callbacks returning
other types are deliberately rejected. Do not depend on the bounded wrapper's
binary layout or mix language modes/library feature configurations across
translation units that use these C++ definitions. Rebuild MicrOSAL and its C++
consumers together when changing modes. A passing C++20 build does not validate
feature-gated C++23 or native C++26 code.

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

## Correctness Hardening and Migration

- Queues retain value-copy semantics: a successful send owns a copy of the
  payload, not the caller's pointer. Ports must not round native word sizes past
  caller storage or mutate a queue when reporting unsupported peek.
- The hardened Linux/POSIX/QNX semaphore implementations enforce the configured
  maximum, including binary limits. The shared hosted RTEMS/INTEGRITY path uses
  the same implementation. A give at the maximum fails; it does not add another
  permit. FreeRTOS uses native bounded semaphores.
- Finite timeout arguments at the backend ABI are OSAL ticks. Native absolute
  timeout APIs must receive a deadline using the clock required by that API.
- Changing a timer period preserves one-shot versus periodic mode. Callback,
  thread, and work-item storage must not be recycled while native users remain.
- Production bare-metal thread creation returns `not_supported`; the former
  shared-stack jump implementation was unsafe. `thread::is_supported` and
  `thread::require_support()` expose this boundary. The hosted test-only
  separate-stack scheduler is unchanged. Production clocks, tick-driven timers,
  and single-context/ISR-safe primitives remain available.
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
  observe it through checked close/flush. Started delayed work on a
  non-reclaiming timer backend must use application-lifetime storage, even after
  successful cancel/flush.
- Pub/sub subscription fails when backing resources did not initialize.
  Unsubscribe returns `false` while a blocking receive holds that slot;
  callers must let receivers finish before releasing the subscription.
- `has_native_memory_pool` describes the implemented allocator, not merely an
  API present in the kernel SDK. ThreadX, PX5, VxWorks, Micrium, ChibiOS, and
  embOS currently use shared emulation. Zephyr's system-clock query returns
  uptime and does not advertise a wall clock.

**API/ABI impact:** existing primitive backend function signatures and opaque
handles are unchanged. The C `osal_delayable_work_handle` and C++
`delayable_work` layouts grow to hold generation/deadline state; pub/sub topic
layouts also grow to track active receivers. Checked lifecycle state and
diagnostic counters change C++ wrapper layouts. Rebuild the library and all
consumers together; do not mix old headers with the new library. Version
`0.1.0` marks this rebuild boundary. The new mutex policy/consistency entrypoints
extend the primitive API; no mailbox or higher-level-helper backend hooks were
added. The C mutex policy descriptor is separate from the unchanged legacy C
mutex configuration.

The installed package discovers its pthread dependency and provides
`MicrOSAL::OSAL`, matching the build-tree alias. The previous installed
`MicrOSAL::microsal` spelling is retained for compatibility.
Package version compatibility is same-minor, not same-major: a `0.0` request
must not accept the changed `0.1` ABI.

## Portable Extensions

### Ownership and routing

The original queue-based pub/sub APIs retain value-copy semantics, including
the legacy raw-pointer `publish_zero_copy` compatibility overload. Genuine
zero-copy is a separate bounded owned-loan transport: a producer exclusively
owns writable pool storage until publication; subscribers receive immutable
loans referring to that same payload. The pool and transport must outlive every
outstanding loan. A slow subscriber can exhaust the pool; exhaustion and
delivery drops are observable, not reasons to overwrite borrowed data.

Typed topic registries provide bounded, allocation-free routing. Registered
topics are borrowed, not owned. Unregister before destroying a topic, and check
the unregister result when a dispatch is in flight. Native routing/zero-copy
traits describe actual backend-native implementations, not the new portable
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

`wait_signal` and the new `object_wait_set` overload use a native semaphore
wakeup. This is **explicit opt-in**: every producer must mutate observed state
and then notify the supplied signal. Unmodified C/backend producers do not
automatically subscribe. One concurrent consumer is allowed per signal.
Readiness predicates must be nonblocking and noexcept. Existing polling waits
remain available. Bare-metal semaphore waits spin, so `wait_signal::is_supported`
is false on that backend, including its hosted test scheduler; use polling there.
Thread-only cancellation and independently gated ISR
notification must not be confused; see [design](design.md).

### Checked lifecycle and mutex policies

Mutex, semaphore, queue, timer, work queue and thread wrappers retain
`initialization_status()`. Existing convenience constructors and void/bool
operations remain; checked operations expose native errors. Explicit `close()`
is idempotent and preserves a valid handle on failure. Work shutdown and thread
join/detach are cooperative lifecycle boundaries; destruction does not force
thread termination or guarantee successful shutdown. Close/check results before
destroying wrappers when backend lifecycle restrictions can apply. The
fail-fast delayed-work and stop-callback destructors described above are
intentional exceptions to best-effort destruction.

`mutex::checked_lock_guard` owns a lock only after successful acquisition or
`owner_died`. A robust mutex returning `owner_died` is **already acquired**:
repair state and call `consistent()` before unlocking; otherwise subsequent
locks return `not_recoverable`. Legacy boolean and unchecked guard APIs must not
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
timer requires a later `start()` or `reset()` to arm it. This intentionally
corrects ports that previously started a stopped timer during `set_period()`.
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
`delayable_work_backend` requires `can_reclaim_after_start`; on Zephyr SMP,
`delayable_work::is_supported` is therefore false. Constructing the C++ helper
there leaves it invalid without allocating a timer; scheduling returns
`not_initialized`, and C helper creation returns `not_supported`. Use a
reclaimable backend or application-lifetime primitives instead of scheduling
transient delayed work. The native timer reclamation restrictions still apply
to direct timers.
Support for dispatch does not imply that its backing timer can be reclaimed.

### Operational diagnostics

`diagnostic_snapshot` / `diagnostic_counters` provide allocation-free 32-bit
counters and independently sampled gauges. Global resource snapshots cover
owning C/C++ frontend handles and the instrumented shared emulated memory/work
control pools. Instance queue/work statistics record task-context operations,
failures, drops and observed backlog; loan transports expose their own pool
and delivery statistics. Capacity zero means unknown/unbounded, not an empty
kernel pool. These are instrumentation scopes, not an inventory of every
native SDK allocation.

Snapshots are approximate under concurrency; counters wrap modulo 2^32. They
are not transactionally consistent, resettable performance traces or hardware
latency guarantees. Counter updates with retry loops are thread-context only:
ISR operation paths intentionally do not record these statistics. Shared pool
high-water marks measure occupied control slots. Queue/work backlog is an
observation, not a guarantee that a worker has remained idle since the snapshot.
`osal_c_diagnostics_read` exposes the same global resource snapshots to C.
Standalone CMake selects the mode with `OSAL_DIAGNOSTICS=AUTO|ON|OFF`, default
`AUTO`; Zephyr exposes the equivalent Kconfig choice. `AUTO` enables counters
only when uint32 atomics are always lock-free. Explicit `ON` is rejected at
compile time on targets without that property. `OFF` returns zero snapshots
from C++ diagnostic objects and `not_supported` from the C read API, while
invalid C arguments still return `invalid_argument`.

### Native-port limitations

- Zephyr, ThreadX, PX5, Micrium, and embOS reject thread detach with
  `not_supported`, keeping the live handle available for join.
- Zephyr rejects work-queue flush/destruction from ISR context or the queue's
  own worker with `not_supported`; perform lifecycle operations from an
  independent task.
- ThreadX, PX5, Micrium, and embOS queue peek returns `not_supported` without
  removing a message. ThreadX/PX5 queues reserve 256 native words per slot and
  accept at most 16 native words per item; configurations exceeding either
  bound fail explicitly.
- Micrium/embOS queue waits and ChibiOS event waits poll once per native tick.
  Their byte-copy critical sections must be included in target interrupt
  latency budgeting; these are not hardware latency guarantees.
- CMSIS-RTOS v1 queue count/free snapshots include in-flight send reservations.
- ChibiOS priority changes support only the current thread; changing another
  thread's priority returns `not_supported`.
- ThreadX, PX5, Micrium, ChibiOS, embOS, VxWorks, NuttX, CMSIS-RTOS v1 and v2
  timer destruction returns `not_supported` after **any start attempt**, even
  after stopping or callback completion. The handle and pool slot are retained
  permanently because callback quiescence has not been verified against those
  SDKs. Keep the wrapper and callback context alive; use application-lifetime
  timers or avoid starting them when reclamation is required. This is a safety
  restriction, not a reusable native lifecycle implementation.
- CMSIS-RTOS v1 join returns `not_supported` without terminating the thread or
  surrendering its handle. CMSIS-RTOS v2 lifecycle failures retain ownership.
- Micrium period changes are supported only before the first timer start
  attempt. ChibiOS, embOS, VxWorks and NuttX support stopped period changes,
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
  begins after the previous callback completes. Code relying on overlapping
  callbacks or fixed-rate catch-up must be adapted.

Native SDK-dependent paths require SDK compilation and target verification.
Passing the portable queue contract tests on Linux is not evidence that each
native adapter was built or that SMP/ISR/callback quiescence is certified.
Configured semaphore-maximum enforcement remains a native-port conformance
requirement. These native adapters now enforce the configured maximum through
native ceiling operations or bounded bookkeeping; the SDK-dependent changes
are not certified by hosted tests. PX5 bookkeeping retries are bounded and may
return `would_block` under contention without giving a semaphore token.
Semaphore control/metadata defaults are 16 for `OSAL_TX_MAX_SEMS`,
`OSAL_PX5_MAX_SEMS`, `OSAL_UC_MAX_SEMS`, `OSAL_CH_MAX_SEMS`,
`OSAL_EMBOS_MAX_SEMS`, `OSAL_CMSIS1_MAX_SEMS`, and `OSAL_CMSIS2_MAX_SEMS`;
`OSAL_VX_MAX_SEMS` and `OSAL_NX_MAX_SEMS` default to 64. QNX uses host-managed
allocations rather than a fixed metadata limit. Exhaustion is reported instead
of discarding the ceiling contract.

## Validation Boundary

| Configuration | Evidence | Limit |
| --- | --- | --- |
| Linux and POSIX | Native host OS CMake/doctest suites run by CTest in CI | Does not prove target real-time behavior |
| RTEMS and INTEGRITY | Hosted POSIX-profile regression suites | Not compiled against RTEMS/INTEGRITY SDKs |
| Bare-metal | Hosted self-tick/context regression helper | Not a production board/context-switch port |
| FreeRTOS v11 | POSIX simulation doctest suite; static Cortex-M4F kernel/backend cross-build in CI | The cross-build is compile evidence only; neither lane executes on a board or proves ISR timing |
| ThreadX v6.4.2 | Pinned real SDK, full adapter build and focused Linux/GNU-port runtime suite; CI job configured | Linux-port simulation, not board/ISR/SMP sign-off; started-timer reclamation remains unsupported |
| NuttX main | `sim/nsh` built-in test application in CI | It does not exercise a deployed board configuration |
| Zephyr v3.7.0 LTS and v4.5.0 | `native_sim` and nRF52840 Renode ztest CI targets; v4.5 additionally runs the two-CPU `qemu_x86_64` SMP profile and publishes Cortex-M4F image section reports | Timer-callback ISR assertions and simulator results are not physical-device qualification; size reports describe the full test image, not OSAL-only cost |
| PX5, VxWorks, Micrium, ChibiOS, embOS, CMSIS-RTOS v1/v2, and QNX | Documented integration contracts | Required SDKs, BSPs, simulators, or toolchains are not provisioned in GitHub-hosted CI |

The detailed test inventory, known gaps, and backend-specific commands are in
[`TestCoverage.md`](TestCoverage.md). Backend integration requirements are in
[`backend_integration.md`](backend_integration.md).

The v0.3 qualification focus is FreeRTOS and Zephyr: both retain hosted/kernel
simulation coverage, and FreeRTOS adds a static-allocation Cortex-M4F
cross-build while Zephyr adds an explicit `qemu_x86_64` SMP capability
regression and kernel timer-expiry ISR checks. These establish reproducible build and simulated
execution gates, not a declaration of complete physical-board qualification.
Physical Cortex-M qualification remains outstanding until a named board,
toolchain, configuration, and passing on-device run are recorded.

## Release Verification

For a hosted Linux release check, run:

```bash
CLANG_FORMAT=clang-format-18 ./scripts/format.sh --check
cmake -B build -DOSAL_BACKEND=LINUX -DOSAL_BUILD_TESTS=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
rm -rf docs/doxygen/html docs/doxygen/latex docs/doxygen/xml
doxygen Doxyfile
```

Run the backend-specific suites needed by the target release, then complete
board-level functional, timing, memory, and fault-injection validation with
the selected compiler, RTOS configuration, and hardware. CI and simulator
results are regression evidence, not a claim of deployment readiness.
