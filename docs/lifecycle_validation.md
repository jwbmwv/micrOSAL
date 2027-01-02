# Lifecycle and performance validation

The [capability matrix](capability_matrix.md) describes compile-time declarations.
The table below records evidence for this review. A hosted build checks integration
with the host libraries. Hardware scheduling, ISR timing and SMP safety require
separate validation on the deployed target.

| Backend | Join and work queue | Timer after start | Evidence |
| --- | --- | --- | --- |
| Linux, POSIX | pthread join, retry partial teardown | Watcher join | Linux 48/48 and POSIX 44/44, including native fault injection |
| ThreadX | Wait for normal completion, drain worker | Generation check, retry while callback runs | 6.4.2 Linux/GNU simulation, 17/17 with each of the default and reduced queue pools |
| FreeRTOS | Completion semaphore and parked task | Requires running scheduler and supported daemon context | v11 POSIX simulation, 77/77 in each of the static and dynamic profiles |
| Zephyr | Native join and queue drain | UP task context only | 4.4.2 native_sim UP, 129 passed and one expected skip |
| Bare metal | Hosted scheduler only | Cooperative tick processing | 6/6 hosted tests and Cortex-M4 object and link checks |
| RTEMS, INTEGRITY | Shared POSIX adapter | Watcher join | Host compilation only |
| NuttX | pthread join, shared kernel queue | Synchronous work cancellation | sim/nsh, 35/35 tests |
| QNX | pthread join and emulated queue | Watcher join | Source review only |
| PX5 | Completion polling | Retained | Source review only |
| embOS | Reclaim parked task after entry returns | Retained | QEMU Cortex-M3 join and event tests, no timer qualification |
| Micrium | Reclaim parked task after entry returns | Retained | Source review only |
| ChibiOS | Requires wait-exit for join and worker creation | Retained | Source review only |
| VxWorks | Requires taskWait | Retained | Source review only |
| CMSIS-RTOS v1 | Join and work queue unavailable | Retained | Host and Cortex-M33 compile checks |
| CMSIS-RTOS v2 | Native join | Retained | Host and Cortex-M33 compile checks |

NuttX uses a shared kernel worker. A slot remains occupied until the callback
returns or kernel cancellation succeeds. Flush waits for all outstanding slots
and can be extended by new submissions. Submission requires task context because
the adapter protects slot bookkeeping with a mutex. Only Zephyr advertises
ISR submission. Use `has_isr_work_queue_submit` when selecting the ISR path.

Retained means the backend denies reclamation after any start attempt. Use
application-lifetime storage on those ports. Serialize close with other public
operations. After partial teardown only retry close. Keep all backing storage
alive until success. The pthread tests inject failures during both condition
variable initializations and both destruction stages. A join hook releases a
running callback after pending work has been cancelled. This checks shutdown
while a callback runs without racing two owners of the same wrapper.

## Recovery validation on 2026-12-28

The Linux C and C++ ABI baselines, guard mismatch tests and installed
package test passed. All 699 fixed capability assertions across 17
backends passed. ASan with UBSan and a separate TSan build each passed
19 targeted Linux tests including resource stress. Ten targeted Linux
tests also passed with diagnostics enabled. The native fault and emulation
concurrency suites passed ten consecutive runs on both hosted backends.
The Linux delayed-work fault suite also passed ten consecutive runs.
These checks do not establish native runtime behavior.

The Linux build with section splitting, LTO and a 128-tick pool probe
interval passed ten targeted tests. The GNU linker can only wrap unresolved
calls. With `CMAKE_INTERPROCEDURAL_OPTIMIZATION=ON`, OSAL fault-injection
callers use separate translation units without LTO. The delayed-work test
also compiles its own copy of the C bridge so the linker can intercept
calls from C helpers. The production library retains LTO. Without that
separation, the test could bypass the timer hook and miss the callback.

## Reproduction

Run `python3 scripts/capability_matrix.py --check --compiler c++` to compare
the generated reference with C++ declarations for fixed cells. Conditional
values need builds with the corresponding SDK configuration.

Run the [SDK and hosted tests](TestCoverage.md). The shared lifecycle test
performs 32 worker and timer ownership cycles on Linux, POSIX, FreeRTOS and
ThreadX. Linux sanitizer runs cover queue, thread, timer, work queue, checked
lifecycle, backend conformance, emulation concurrency and resource stress.

```sh
cmake -S . -B build-perf -DOSAL_BACKEND=LINUX -DMICROSAL_BUILD_BENCHMARKS=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-perf --target microsal_contention microsal_benchmarks
build-perf/benchmarks/microsal_benchmarks
build-perf/benchmarks/microsal_contention
bash scripts/measure_object_ram.sh
bash scripts/measure_backend_size.sh --check
bash scripts/measure_linked_size.sh --check
```

For the latest before-and-after measurements and CI checks, see the
[performance report](performance.md).

## Earlier Linux performance sample

One x86-64 run on an Intel Core Ultra 7 268V with GCC 13.3, diagnostics off,
32-bit ticks and 100,000 samples per participant. Queue times include blocked
producer time from before send through receipt. Semaphore and event operations
measure uncontended pairs. Scheduler preemption affects the maximum.

| Operation | Ops/s | p50 ns | p99 ns | Observed max ns |
| --- | ---: | ---: | ---: | ---: |
| Mutex, 1 thread | 27,297,911 | 17 | 21 | 5,940 |
| Mutex, 2 threads | 7,388,101 | 53 | 613 | 215,800 |
| Mutex, 4 threads | 8,213,066 | 26 | 6,595 | 1,079,774 |
| Mutex, 8 threads | 5,959,943 | 27 | 24,484 | 883,926 |
| Semaphore give/take | 18,896,230 | 37 | 42 | 11,972 |
| Event set/wait | 11,304,403 | 66 | 78 | 71,012 |
| Queue depth 1 | 34,751 | 35,879 | 115,608 | 4,961,054 |
| Queue depth 64 | 2,520,522 | 10,677 | 34,091 | 209,319 |

Use matching machines and workloads for comparisons. These samples establish
no hard real-time bound. CI gates deterministic size changes. Timing remains
informational on shared runners.

## Cortex-M4 backend size

GNU Arm Embedded 13.2.1, Thumb, -Os, diagnostics off. Minimal retains clock
ticks and mutex create/lock/unlock/destroy through section garbage collection.
Full includes the complete bare-metal backend object. Flash estimates add text
and initialized data. Static RAM adds initialized data and BSS. Neither includes
the application, runtime libraries or final linker alignment.

| Profile | Flash bytes | Static RAM bytes | CI ceilings, flash / RAM |
| --- | ---: | ---: | ---: |
| Minimal | 462 | 93 | 512 / 128 |
| Full | 9,448 | 5,255 | 10,240 / 6,144 |

Explicit pool initialization removed startup references to unused pools.
Minimal BSS dropped from 2,969 to 89 bytes. The largest individual compiler
stack estimate was 64 bytes in the event wait helper. Whole-call-chain and ISR
stack high-water marks still need target measurements. See the
[object and pool breakdown](memory_measurements.md) for allocation sizes.


## Native failure and cleanup checks

On Linux hosts using GNU or Clang, `test_native_faults` wraps native calls in
the Linux and POSIX builds. A failed semaphore close leaves the handle valid
for retry. A failed pool permit post leaves the block allocated to the caller,
who can retry deallocation. The POSIX timer check injects five successful
condition wakes and verifies that the absolute deadline stays unchanged.

After partial teardown, retry only the C++ wrapper’s `close()` or the
corresponding C destroy operation. Tests cover pools, event flags, stream
buffers, message buffers, barriers, condition variables and read-write locks.
On a failed native destroy, the wrapper retains ownership until a successful
retry. A second close then succeeds without touching the backend.

The NuttX simulator exercises normal cleanup. CMSIS-RTOS v1 and v2 compiled
against CMSIS_5 headers on x86-64 and Cortex-M33 with GCC. Micrium, VxWorks
and QNX changes to native error handling received source review. Hosted
tests do not qualify these SDKs or native RTEMS and INTEGRITY scheduling.

### Synchronization fault coverage

| Test | Injected fault | Verified behavior |
| --- | --- | --- |
| `test_native_faults` | C notification condition destruction fails | Reuse stays blocked until a successful destroy retry |
| `test_delayable_work_faults` | C timer destruction fails | The helper retains synchronization resources and permits destroy retry |
| `test_native_faults` | Invalid or unexpected semaphore poll result | Returns `invalid_argument` or `unknown` and preserves the permit |
| `test_native_faults` | Ten pool destroy failures with explicit retries | All ten creations succeed with eight default control slots |
| `test_native_faults` | Pool destruction fails at scope exit | Fatal hook receives control |
| `test_native_faults` | Read/write guard acquisition or release fails | No entry or unlock on failed acquisition, exactly one attempt on failed release |
| `test_emulation_concurrency` | Partial or persistent cancellation broadcast failure | One retry wakes both flushers or invokes platform recovery |
| `test_native_faults` | Nonblocking pool guard failure | No permit consumed |
| `test_native_faults` | Timed guard failure with zero, one or two failing posts | Exactly one block remains claimable in a one-block pool |
| `test_native_faults` | Guard failure and two failed rollback posts with a waiting peer | Both finite and indefinite waits recover the block without another post |
| `test_native_faults` | Transient mandatory acquisition failure | A single retry succeeds |
| `test_native_faults` | Native mutex release fails in a child process | Platform recovery receives `not_owner` and takes control |
| `test_native_faults` | Event set or clear guard failure | Bits remain unchanged |
| `test_native_faults` | Event wake failure followed by a retry | A blocked waiter receives the retried notification |
| `test_native_faults` | Event waiter fails to reacquire the guard | Wait returns an error without clearing the bits |
| `test_emulation_concurrency` | Failed condition notification | The same waiter remains eligible for retry |
| `test_emulation_concurrency` | Failed read-write lock and barrier broadcasts | Unlock remains retryable and barrier generation stays unchanged |

The same suites cover deadline wraparound, sentinel waits without clock
reads, and notification of a waiter in the final word of a 65-slot bitmap.
They exercise wrapped message headers, unrepresentable frame lengths and
failure at each of the two semaphore creation steps for both buffer types.

These checks run on Linux hosts with the Linux and POSIX backends.
`scripts/check_emulated_sync.py` detects standalone discarded mutex,
semaphore and condition variable calls in shared emulation files and the C adapter. Review
nested expressions and the recovery logic separately. See the
[recovery contract](RELEASE_CONTRACT.md#shared-emulation-recovery).
