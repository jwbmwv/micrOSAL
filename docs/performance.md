# Performance and resource budgets

## Linux measurements

The paired run used the same benchmark source linked separately to the original
and optimized static libraries. Both used GCC 13.3, C++20, Release, diagnostics
off, 32-bit ticks and an Intel Core Ultra 7 268V. The lifecycle process was
restricted to logical CPUs 0 and 1. Each table entry is the median of 11 runs
in alternating order. Each run reports the median of seven inner samples.
These measurements include the wrapper calls. They depend on host scheduling.

| Operation | Before, ns | After, ns | Change |
| --- | ---: | ---: | ---: |
| Uncontended timed mutex lock and unlock | 30.96 | 12.03 | −61.1% |
| Binary semaphore give and timed take | 44.21 | 27.64 | −37.5% |
| Queue try-send and try-receive, depth 7 | 24.23 | 21.88 | −9.7% |
| Allocate and free the last of 256 blocks | 40.15 | 39.72 | −1.1% |
| Empty wait-set poll | 82.56 | 74.90 | −9.3% |
| Reset an armed timer | 438.14 | 254.57 | −41.9% |
| Submit and flush 32 callbacks | 32,992.50 | 32,778.66 | −0.6% |

Pool reuse and hosted callback batches were close to baseline. The emulated
worker test counts semaphore posts directly. A burst of seven items, cancellation
and refill during a running callback required one wake in total.

Hosted timed mutex and semaphore calls attempt immediate acquisition before
constructing the blocking deadline. Contention can cost an additional attempt.
The queue still uses one deadline across mutex acquisition and condition waits.
Ring wrap uses a comparison for arbitrary capacities. Waiter registration
and notification decisions share the predicate mutex. Linux timer reset uses
a single timerfd rearm. POSIX uses a single watcher signal and skips redundant
stops. Both hosted wait sets use kernel readiness results directly.

## Contention

A separate comparison alternated five runs of each build across the full
eight-CPU affinity set. The table shows the median throughput and median of
the per-run p99 values. Both queue tests use one producer and one consumer.

| Workload | Before ops/s | After ops/s | Before p99 ns | After p99 ns |
| --- | ---: | ---: | ---: | ---: |
| Mutex, 2 threads | 8,005,822 | 8,091,087 | 598 | 591 |
| Mutex, 4 threads | 8,659,249 | 8,506,948 | 3,447 | 1,805 |
| Mutex, 8 threads | 7,081,964 | 6,965,518 | 18,336 | 20,902 |
| Queue depth 1 | 31,845 | 31,629 | 110,224 | 124,053 |
| Queue depth 64 | 2,154,952 | 2,155,352 | 58,809 | 57,170 |

Queue throughput changed by less than 1%. Depth-one p99 rose 12.5% and
eight-thread mutex p99 rose 14.0%. These are below the proposed 15% alert
threshold. Eight-thread p99 ranged from 948 to 26,436 ns in the original
build alone. Repeat on dedicated hardware before drawing scheduling conclusions.

## Phase 2 queue and worker measurements

In five alternating Linux Release runs on WSL2 pinned to CPUs 0 and 1,
the timed queue fast path raised median depth-one throughput from 39,363 to
41,038 transfers/s (+4.3%). Depth 64 moved from 2,331,695 to 2,317,615
(−0.6%). Each run transferred 100,000 messages per depth. Individual
depth-one results with the change ranged from 36,784 to 43,743 transfers/s.
The runs overlap, so the magnitude of the gain is uncertain. A ready finite
send or receive now makes zero deadline conversions. Contended operations
reuse a condition deadline across spurious wakes.

A completed finite pthread flush also skips deadline conversion. Workers
signal a flush when the earliest registered snapshot retires. With one
flush waiting for 32 queued callbacks, the progress test requests one
broadcast instead of 32. Later snapshots re-register after waking. A
timed-out snapshot can cause one extra broadcast. Callbacks still dequeue
individually so cancellation can remove pending items during a callback.
Batch timing remains scheduler-sensitive.

A separate final run of `performance_report.py` on CPUs 0 and 1 recorded
all 47 metrics after one warmup and five measured runs. Medians were
40,312 transfers/s at depth one, 2,219,864 at depth 64 and 26.97 µs per
32-callback batch. The earlier Phase 1 batch median was 26.44 µs. The
broadcast reduction did not yield a clear batch timing improvement.

## Code, RAM and stack

On Cortex-M4 with GNU Arm Embedded 13.2.1, the largest individual compiler
stack estimate for the event wait helper fell from 80 bytes before
consolidation to 72 in Phase 1 and 64 in Phase 2. The minimal profile now
includes interrupt masking for the 64-bit tick counter. Its earlier object
estimate left an atomic runtime dependency unresolved. These object figures
exclude the application, libraries, linker alignment and whole-call-chain
stack usage.

| Compiler option | Minimal flash | Full flash | Full static RAM |
| --- | ---: | ---: | ---: |
| -Os before consolidation | 376 | 10,101 | 5,415 |
| -Os Phase 1 | 376 | 9,373 | 5,255 |
| -Os Phase 2 | 462 | 9,391 | 5,255 |
| -Oz Phase 2 | 462 | 9,391 | 5,255 |
| -O2 Phase 2 | 544 | 14,010 | 5,255 |
| -Os after recovery fixes | 462 | 9,448 | 5,255 |

The shared deadline helper skips clock reads for `NO_WAIT` and
`WAIT_FOREVER`. Finite operations reuse their starting tick across retries.
Stream and message buffers share byte copying and semaphore management.
Message producers publish the header and payload with a single release store.
The stream trigger level remains specific to stream buffers.

An exhausted emulated pool checks for deferred permits every 16 ticks
by default. For fewer idle wakeups, compile the backend with
`-DOSAL_EMULATED_MPOOL_MAX_PROBE_TICKS=128U`. A simulated 500-tick wait
then takes four semaphore waits instead of 32. Normal releases still wake
sleepers immediately. After two failed rollback posts, the next recovery
check can take up to 128 ticks plus scheduling delay. The setting must be
positive and below `WAIT_FOREVER`. Finite waits clip the last sleep to the
remaining budget.

### Linked Cortex-M4 workload

The link check retains the tick ISR entry, a four-element queue and event
flags at `-Os` with newlib-nano and nosys stubs. It omits BSP startup and
uses the default linker layout. The result measures a synthetic workload.
Hardware boot, stack usage and ISR latency need separate qualification.

| Profile | Flash bytes | Static RAM bytes |
| --- | ---: | ---: |
| Section garbage collection | 10,377 | 1,772 |
| Section garbage collection and LTO | 9,673 | 1,760 |
| CI ceiling per image | 12,288 | 2,048 |

For GNU-compatible builds, `-DOSAL_SPLIT_SECTIONS=ON` enables function
and data sections on the library. Pass `-Wl,--gc-sections` when linking
the firmware and retain ISR vectors in the target linker script. Use
compatible LTO settings for the application and library.

For the Linux lifecycle executable, enabling CMake interprocedural optimization
reduced the GNU size text column from 71,929 to 19,684 bytes. This is the
linked benchmark including its selected library code. LTO remains opt-in with
`-DCMAKE_INTERPROCEDURAL_OPTIMIZATION=ON`. Check linker and SDK compatibility
before choosing it for firmware.

## Reproduction and regression policy

```sh
cmake -S . -B build-perf -DOSAL_BACKEND=LINUX -DMICROSAL_BUILD_TESTS=OFF -DMICROSAL_BUILD_BENCHMARKS=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-perf --parallel --target microsal_lifecycle microsal_contention
python3 scripts/performance_report.py build-perf/benchmarks --output baseline.json
# Rebuild after changes, keeping the same machine and configuration.
python3 scripts/performance_report.py build-perf/benchmarks --baseline baseline.json --output current.json --enforce
bash scripts/measure_backend_size.sh --check
bash scripts/measure_linked_size.sh --check
OSAL_SIZE_OPT=-O2 bash scripts/measure_backend_size.sh
bash scripts/measure_object_ram.sh
```

Shared CI and the local default discard one warmup and archive five measured
runs. For fixed placement, prefix both commands with the same `taskset -c`
CPU list, for example `taskset -c 0,1 python3 scripts/performance_report.py ...`.
Timing comparisons are advisory by default. On a controlled runner, enforcement
fails for a throughput drop over 10%, p99 growth over 15% or lifecycle time
growth over 10%. Use the same hardware, load, CPU affinity, toolchain, tick
configuration and diagnostics settings. Reports must match on platform, CPU model,
affinity, run count, warmup count, recorded CMake settings, compiler version
and metric names. Regenerate older baselines with this script. Enforcement
requires the CMake build tree. Keep system load and power settings stable
across comparisons.

The Cortex-M4 CI job enforces the [flash and RAM ceilings](lifecycle_validation.md#cortex-m4-backend-size)
and rejects unbounded dynamic frames or individual frames above 80 bytes.
Measure actual high-water marks and hardware timing separately.
