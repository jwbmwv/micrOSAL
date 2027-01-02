# MicrOSAL — Test Coverage

See the [lifecycle matrix](lifecycle_validation.md) for the latest verification scope.

This document catalogues what is and is not tested. It is updated manually
whenever tests or CI configurations change. The repository has these suites
and target checks:

- **Hosted/doctest suite** — core primitive and bus test binaries built with CMake, run via CTest; this includes the
  four bus/pubsub executables under `tests/bus/` and is used in CI for Linux, POSIX, Bare-metal,
  RTEMS, and INTEGRITY backend validation.
- **FreeRTOS/doctest suite** — `tests/freertos/src/`, built with CMake, run via
  CTest; uses the FreeRTOS-Kernel v11 POSIX simulation port (runs as a Linux process, no emulator
  required).
- **FreeRTOS Cortex-M4F cross-build** — `tests/freertos/arm_target/` builds the
  pinned FreeRTOS v11.1.0 kernel and MicrOSAL backend with GCC's `GCC_ARM_CM4F`
  port and dynamic allocation disabled. This validates target compilation, not
  a linked application or runtime behavior.
- Linux and POSIX work-queue tests inject a native join failure before
  reaping the worker or timer watcher, then retry cleanup. ThreadX tests
  join a sleeping entry and shut down immediately after three submissions.
- **ThreadX/doctest suite** — `tests/threadx/src/main.cpp`, built with CMake
  against a pinned ThreadX v6.4.2 SDK and its Linux/GNU port; the full adapter
  and C bridge are compiled, linked to the real kernel, and exercised under its
  scheduler.
- **NuttX/doctest suite** — `tests/nuttx/src/main.cpp` built as a NuttX builtin application;
  runs inside the NuttX sim/nsh simulator on x86-64 Linux.
- **Zephyr/ztest suite** — `tests/zephyr/src/main.cpp` and `portable_features.cpp`, built with Twister or `west build`;
  targets the Zephyr backend on `native_sim` (Linux process), `qemu_x86_64`
  (two-CPU SMP), and `nrf52840dk/nrf52840` (Renode SoC simulation).
- The Zephyr suite calls semaphore, event-flag and stream-buffer ISR APIs from a kernel
  timer-expiry callback and asserts `k_is_in_isr()`. CI runs the regression on
  `native_sim` and the nRF52840 Renode model. This verifies kernel ISR-context
  behavior in those environments, not physical interrupt latency or board
  qualification.
- The Zephyr suite exhausts its configured mutex control pool, verifies
  allocation failure, then checks that closing a mutex makes the slot
  available again. FreeRTOS simulator tests already cover pool exhaustion and
  recovery for static and dynamic allocation modes.
- Zephyr v4.5 CI also runs a two-CPU `qemu_x86_64` profile to test that
  delayed work is rejected when timer reclamation after start is unsafe.
- **Zephyr Cortex-M0+ compile check** — a minimal app under
  `tests/zephyr_m0plus/` is built for `nucleo_l073rz` on Zephyr v4.5.0. This
  catches target/compiler and link regressions but does not execute on hardware
  or a simulator.
- **Bus add-on suite** — the hosted Linux matrix runs all four binaries.
  The independent `bus-test` job runs the LCD, premium and backend tests.

---

## Shared conformance

Linux and POSIX (`test_embedded_adapters`), FreeRTOS (doctest) and Zephyr
(ztest) run the same twelve checks in `tests/portable_feature_checks.hpp`:

- Queue capacity, FIFO and value copies; C queue poll versus finite timeout;
  semaphore limits, poll, timeout, recovery and close. ThreadX and hosted
  bare-metal also run this queue and semaphore subset.
- A second thread polls a held mutex, then performs a finite wait. The test
  checks both error codes. ThreadX uses a dedicated completion handshake.
- Event matching and clearing, SPSC stream thresholds, wraparound and
  all-or-nothing writes, notification slot isolation and pending values.
- Memory-pool exhaustion and reuse; inactive timer period changes, one-shot
  callback completion on reclaimable profiles and checked close. On Zephyr
  SMP the test never starts a transient timer and checks delayed-work gating.
- Owned loans, typed routing, stop callbacks, cross-task readiness and
  cancellation, multi-object waits, mutex policy and diagnostics. Embedded
  profiles additionally reject missing caller-provided thread stacks.

## Hosted regression checks

- `test_native_faults` checks semaphore error mapping, retryable teardown
  across seven C++ wrappers and fatal recovery on a failed pool destructor.
  Child processes verify that failed read and write acquisitions prevent
  entry and that a failed release is attempted only once.
- `test_emulation_concurrency` registers two indefinite flush waiters before
  cancellation. The first broadcast wakes one waiter and reports a transient
  failure. The retry must release both without new work. A second test
  forces both attempts to fail and checks the synchronization hook.

- `test_emulation_concurrency` holds the condition variable's internal
  guard across polling and timed waits and verifies caller mutex ownership.
- Linux and POSIX check both reader and writer acquisition under contention.
  The work queue test observes entry to the pthread condition wait before
  cancelling pending callbacks and releasing the running callback.
- `test_queue` injects interrupted sleep and spurious wakes and exercises
  a held queue mutex on Linux and POSIX with GNU-compatible linker wrapping.

- `test_clock` checks fixed-frequency and runtime-period conversions with
  fractional rates, 16-bit saturation boundaries, maximum durations,
  intermediate-product overflow and reverse-conversion saturation.
- Linux/POSIX backend conformance and shared-emulation concurrency regressions
  exercise synchronization, timeout, and buffer contracts.
- `test_backend_conformance` drives the shared `tick_extender` with fake 16-
  and 32-bit counters: wraps at the maximum allowed half-period gap, a first
  read in the upper half, a retry when another reader advances mid-read, four
  concurrent readers, 64-bit passthrough, signed millisecond saturation and
  exact conversion at frequencies up to `UINT64_MAX`. The lock-free
  compare-and-swap is not deterministically covered:
  it only matters when a reader stalls for two half periods mid-read.
- Portable adapter tests check exact byte copies with guard bytes and
  non-destructive unsupported peek.
- Linux delayed-work fault injection exercises failed timer stop/close, rejected stale
  expiry, dispatch-error consumption, failed pub/sub backing queues, and receiver
  slot retention through both C++ and C helper surfaces. C++ close timeout/retry,
  destructor draining, and fail-fast cleanup are covered. Stop-callback tests
  verify fail-fast persistent unregister errors and late-registration cleanup.
- The first README C++ example is extracted and compiled by the Linux/POSIX
  build, then executed as a test.
- An installed-package consumer builds and runs with `MicrOSAL::OSAL` and
  its `MicrOSAL::microsal` alias. Package checks reject an older major and a
  newer patch request, and the installed tree is relocated before consumer
  configuration. The package test also builds and runs a pure-C11 consumer.
- Linux x86-64 checks public C structure layouts/enumerations and representative
  C++20 type layouts in the default diagnostics-off profile against the
  checked-in 1.0.0 ABI snapshot. This profile catches accidental drift; it does
  not certify every target ABI.
- Linux link probes accept a different minor and an omitted diagnostics macro
  against an `OFF` library, and reject major, tick-width, diagnostics and
  message-length type mismatches.
- Wait-set tests own pipes rather than assuming stdin is epoll-compatible.
- Standalone configuration rejects version drift across the public header,
  CMake project, and Doxyfile. A hosted CTest script exercises matching,
  mismatched, missing/malformed, duplicate, and quoted declarations using
  isolated generated fixtures.

Conformance and concurrency tests are regression evidence. Host threads and
injected callbacks alone do not establish ISR, SMP, or hardware timing behavior.
The Zephyr timer callback test checks kernel-reported interrupt context in
simulation; it is not physical-board ISR evidence.
Counts below are recorded results for the stated profiles; the current runner
output is authoritative for a checkout being tested. The Linux suite also runs
in C++23 mode. C++26 library-specific features use an advisory CI configuration
and are not a required release gate.

## Backend under test

### Shared portable extensions

The registered binaries cover owned-loan identity/no-copy fanout and release,
typed registry dispatch/unregister/cycle handling, bounded stop callbacks,
lost-wakeup/cancellation races, native semaphore wake fault injection, checked
initialization/close failures and ownership retention, mutex inheritance and
robust recovery, and actual diagnostics. Lifecycle fault injection wraps
creation/destruction rather than inferring error preservation from `valid()`.

Installed-package tests verify consumer discovery, build, execution, and the
compatibility behavior selected for the package version. Portable and hosted
results do not certify unprovisioned native SDKs, physical ISR behavior, or
hardware real-time behavior.

Bare-metal explicitly rejects event-driven native waiting: its timed semaphore
operation spins rather than providing a native blocking wake. Cancellation and
polling remain available. Native SDK-independent header policy checks cover all
17 backend selectors; they do not compile the corresponding native adapter
sources.

### Evidence levels

- **Native host OS:** actual Linux/POSIX primitives run as host processes.
- **SDK-backed simulation:** the real kernel SDK and adapter are compiled and
  run in a kernel/SoC simulator (FreeRTOS, ThreadX, NuttX, Zephyr).
- **Hosted emulation/profile:** bare-metal's test-only context/tick helper and
  RTEMS/INTEGRITY's POSIX profile run on Linux, not their target SDKs.
- **Header policy only:** selector/capability compile checks do not compile
  adapter sources or certify a backend.
- **Hardware:** none of these host/simulator results is physical-board,
  physical-ISR, production-SMP, or hard-real-time sign-off. The QEMU x86_64
  profile is simulated SMP evidence, not hardware qualification.

See the [support matrix](backend_support.md) for the distinction between
maintenance priority and test evidence. The latest Linux/POSIX runs below used
GCC 13.3 and C++20. New builds default to `OFF`; benchmark entries name their
diagnostics mode.

| Backend | Test suite | Emulator / runner | Coverage |
| --- | --- | --- | --- |
| Linux | CMake / CTest (doctest + scripts) | None (native process) | ✅ 48/48 with diagnostics OFF |
| POSIX | CMake / CTest (doctest + scripts) | None (native process) | ✅ 44/44 with diagnostics OFF |
| Bare-metal | CMake / CTest (doctest) | Native process with hosted self-tick/context helper | Hosted regressions; production threads unsupported |
| RTEMS / INTEGRITY | CMake / CTest (doctest) | Hosted POSIX profiles | No native SDK validation |
| FreeRTOS V11.1.0 | CMake / CTest (doctest); GCC_ARM_CM4F cross-build | POSIX simulator; Cortex-M4F target compiler | 77/77 in each allocation mode, including simulated 24-bit combined rollover. Cortex-M4F builds with 16-bit and 32-bit ticks passed with Arm GNU 13.2.1, compile-only |
| ThreadX v6.4.2 | CMake / CTest (doctest) | Real SDK Linux/GNU simulation port | ✅ 17 focused cases / 1,086 assertions locally; CI job configured |
| NuttX (main / sim:nsh) | NuttX builtin app | NuttX sim/nsh on x86-64 | 35/35 last recorded rerun |
| Zephyr (`native_sim`) | CMake / ztest | Native Linux process | v3.7.0, v4.4.0 and v4.5.0 each passed 129 with one expected skip in both the 32,768 Hz and 15-priority profiles |
| Zephyr (`qemu_x86_64`) | CMake / ztest | QEMU x86_64, two virtual CPUs / SMP | v4.5.0: 126 passed, 1 expected skip; SDK 0.17.4 cross-compiler with TLS enabled |
| Zephyr (`nrf52840dk`) | west build / Twister (ztest + Renode) | Renode SoC simulation | CI targets v3.7.0 LTS and v4.5.0; no physical-board result |
| Zephyr M0+ (`nucleo_l073rz`) | west build | Compile/link only | CI build check; no runtime evidence |
| embOS 5.18.0 (SEGGER CMSIS-embOS 1.1.1 pack) | CMake / CTest (`tests/embos/`, semihosting checks) | QEMU `mps2-an385` (Cortex-M3) | 180/180 checks including partial-mask competing clears, ISR posts and simulated long waits in each of seven libraries (`XR`, `R`, `S`, `SP`, `D`, `DP`, `DT`). Local only, because the pack is under the SEGGER Friendly License — ❌ not on CI |
| PX5 / VxWorks / Micrium / ChibiOS / CMSIS-RTOS{,2} / QNX | External SDK or BSP integration | External SDK, BSP, simulator, or non-hosted toolchain/environment required | ❌ Not on GitHub-hosted CI |

Hosted bare-metal validation uses a test-only single-process helper that drives
the bare-metal tick source and cooperative contexts for the doctest binaries.
Production bare-metal builds still require the application to call
`osal_baremetal_tick()` or `osal_baremetal_tick_with_timers()` from the target's
timer interrupt path.

### Size and execution cost

- **Linux x86-64:** the default diagnostics-off profile stores an
  `microsal::semaphore` in 16 bytes and `microsal::queue<std::uint32_t, 8>` in 48 bytes.
  Explicit `ON`/lock-free `AUTO` adds per-instance diagnostic state; the same
  semaphore is 56 bytes, plus its backend allocation.
- **Linux x86-64 microbenchmark:** Intel Core Ultra 7 268V, GCC 13.3, C++20,
  Release (`-O3 -DNDEBUG`), 32-bit OSAL ticks. Three runs each used the
  benchmark's seven-sample median of 200,000 pairs; the table gives the median
  across those runs in ns/pair:

  | Operation | Diagnostics off | Diagnostics on | Standard-library comparison (off/on) |
  | --- | ---: | ---: | ---: |
  | Mutex lock/unlock | 4.41 | 4.36 | `std::mutex`: 2.06 / 2.20 |
  | Binary semaphore give/take | 24.28 | 39.60 | `std::binary_semaphore`: 138.04 / 128.45 |
  | Queue send/receive | 14.11 | 27.05 | `std::deque` push/pop: 1.45 / 1.60 |

  The `std::deque` comparison is not synchronization-equivalent and is shown
  only as a raw container baseline. These hosted results are not embedded
  timing guarantees.
- **FreeRTOS Cortex-M4F:** `arm-none-eabi-size` on the static `MinSizeRel`
  archive (Arm GNU 13.2.1, `-Os`, 32-bit ticks) reported 12,531 bytes of text,
  840 of data and 8,608 of BSS across the adapter, ABI guard and C bridge with
  the default diagnostics-off mode. `AUTO`, which enables diagnostics on this
  target, reported 13,147, 840 and 9,184 bytes.
  These are **unlinked** object totals, not deployed FLASH/RAM usage.
- **Zephyr:** CI uploads `size -A` for each Renode Cortex-M4F test ELF.
  The image includes the test application and kernel.

For board qualification, compare linked images with equivalent native and
MicrOSAL workloads, keeping compiler, SDK, optimization and linker settings
fixed. Record map deltas, stack and pool high-water marks, diagnostics mode,
and latency distributions for uncontended calls and task/ISR handoffs under
load. Host timings are neither target estimates nor worst-case bounds.

### Running the Zephyr suite

The CI release baselines are **v3.7.0 LTS** (SDK **0.16.8**) and **v4.5.0**
(SDK **1.0.1**). Zephyr v4.5 requires CMake **3.28+** and Python **3.12+**.
Use an isolated workspace rather than changing another project's manifest:

```bash
# Start outside any existing west workspace.
west init -m https://github.com/zephyrproject-rtos/zephyr \
    --mr v4.5.0 zephyrproject-4.5
cd zephyrproject-4.5
west update --narrow -o=--depth=1
pip install -r zephyr/scripts/requirements.txt
export ZEPHYR_BASE="$PWD/zephyr"
export ZEPHYR_SDK_INSTALL_DIR=/path/to/zephyr-sdk-1.0.1
MICROSAL_DIR=/absolute/path/to/micrOSAL
west build -b native_sim "$MICROSAL_DIR/tests/zephyr" \
    -- -DEXTRA_ZEPHYR_MODULES="$MICROSAL_DIR"
west build -t run
```

For the retained LTS lane, use a separate workspace pinned to `v3.7.0` and
SDK `0.16.8`. For local native-only validation without the SDK, select
`ZEPHYR_TOOLCHAIN_VARIANT=host` and omit `ZEPHYR_SDK_INSTALL_DIR`; this is host
toolchain evidence, not an SDK or ARM/Renode result.

```bash
# native_sim (fastest)
source /path/to/zephyr-rtos/zephyr-env.sh
"$ZEPHYR_BASE/scripts/twister" -T /path/to/micrOSAL/tests/zephyr -p native_sim \
    --extra-args="EXTRA_ZEPHYR_MODULES=/path/to/micrOSAL"

# nRF52840-DK via Renode (requires Renode portable in PATH)
# 1. Build the test image with twister:
"$ZEPHYR_BASE/scripts/twister" -T /path/to/micrOSAL/tests/zephyr -p nrf52840dk/nrf52840 --build-only \
    --extra-args="EXTRA_ZEPHYR_MODULES=/path/to/micrOSAL" \
    --outdir twister-renode-out
# 2. Run the ELF directly in Renode:
ELF=twister-renode-out/nrf52840dk_nrf52840/zephyr/micrOSAL/tests/zephyr/microsal.ztest.renode_nrf52840/zephyr/zephyr.elf
renode --disable-xwt -e "
  mach create
  machine LoadPlatformDescription @platforms/cpus/nrf52840.repl
  uart0 CreateFileBackend @/tmp/renode_uart.log true
  sysbus LoadELF @${ELF}
  start
  sleep 120
  quit"
cat /tmp/renode_uart.log
```

### Running the C++23 hosted suite

The Linux C++23 CI run requires the feature-gated `std::expected` adapters.
Use the same gate locally to reject missing library support instead of passing
with those tests compiled out:

```bash
cmake -B build-cxx23 -DOSAL_BACKEND=LINUX \
    -DCMAKE_CXX_STANDARD=23 -DOSAL_REQUIRE_STD_EXPECTED=ON -DMICROSAL_BUILD_TESTS=ON
cmake --build build-cxx23 --parallel
ctest --test-dir build-cxx23 --output-on-failure
```

The probe uses the selected compiler, standard mode, and standard-library flags
and requires `__cpp_lib_expected >= 202202L` plus a compilable expected object.
It is rerun on reconfiguration, including changes to an already-configured
build's language mode. C++20 remains the default with this gate off. The newer
`202211L` expected monadic operations are still separately feature-gated.

### Running the FreeRTOS suite

```bash
# FreeRTOS-Kernel v11 is fetched automatically via CMake FetchContent.
cmake -B build-freertos tests/freertos -DCMAKE_BUILD_TYPE=Debug
cmake --build build-freertos -j$(nproc)
ctest --test-dir build-freertos --output-on-failure

cmake -S tests/freertos -B build-freertos-dynamic -DCMAKE_BUILD_TYPE=Debug \
    -DOSAL_FREERTOS_TEST_DYNAMIC_ALLOC=ON
cmake --build build-freertos-dynamic --parallel
ctest --test-dir build-freertos-dynamic --output-on-failure

# 32-bit TickType_t (needs g++-multilib) so the suite crosses a kernel tick wrap.
cmake -S tests/freertos -B build-freertos-m32 -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_C_FLAGS=-m32 -DCMAKE_CXX_FLAGS=-m32 -DCMAKE_EXE_LINKER_FLAGS=-m32
cmake --build build-freertos-m32 --parallel
ctest --test-dir build-freertos-m32 --output-on-failure
```

The test `FreeRTOSConfig.h` sets `configINITIAL_TICK_COUNT` 500 ticks below
2^32. On Linux the POSIX port's `TickType_t` is 64-bit, so only the `-m32`
build exercises the overflow-extended clock across a real kernel wrap.

The Linux simulator uses linker wrappers to release the event mutex when
FreeRTOS V11.1.0 cancels a POSIX condition waiter. The suite exercises
cancellation and competing-task pool churn. To repeat a simulation run,
add `--repeat until-fail:10` to the CTest command.

### Running the ThreadX SDK suite

The self-contained build fetches ThreadX v6.4.2 at commit
`06dabb0ad0403f59889ce85eeb3d48dbd9d3759b` and uses its upstream Linux/GNU port.
On a Linux host with a C/C++ toolchain, CMake, Git, and pthreads:

```bash
cmake -S tests/threadx -B build-threadx -DCMAKE_BUILD_TYPE=Debug
cmake --build build-threadx --parallel
ctest --test-dir build-threadx --output-on-failure --timeout 30
```

The focused cases cover exact odd-sized queue copies and guard bytes,
non-destructive unsupported peek, bounded semaphores, mutex lifecycle, native
thread argument-pointer integrity and pool-slot reuse, stop-callback lifecycle,
timer expiry, stale dispatch rejection, callback close, delayed work,
and a monotonic clock that keeps counting across a real `tx_time_get()` wrap.
The wrap case runs last because it sets the kernel tick to 21 ticks below 2^32.
Cross-task readiness and cancellation each run ten handshakes per invocation,
reusing the shared portable wait-worker check. In-flight callback close verifies
timeout/retry and that another task can acquire source metadata while unregister
waits. Finite semaphore and contended-mutex waits must return timeout only after
the requested native ticks. Exhausting native semaphore slots must preserve
existing objects, reject initialization explicitly, and recover after release.
Joining a sleeping entry verifies completion before the native slot is released.
The adapter passes a bounded context index through the ThreadX entry thunk
so the 32-bit `ULONG` argument does not truncate host pointers.

This compiles the complete adapter against actual SDK headers, unlike the
selector-only checks. It is still a narrow simulator suite, not full primitive
conformance or hardware/ISR/SMP certification. The upstream Linux port uses
pthreads and attempts FIFO scheduling; host permissions and scheduling policy
affect timing, so these checks make no real-time claims.

### Advisory C++26 validation

The `cxx26-test` CI job uses a GCC 16 container and job-level
`continue-on-error: true`: toolchain provisioning, feature-probe, compilation,
or test failure does not fail CI. It requires
`__cpp_lib_inplace_vector >= 202406L`, then builds and runs the hosted Linux
suite in C++26 mode, including the existing bounded-container boundary tests.
A toolchain without the native library feature fails the advisory probe rather
than silently validating fallback storage. This job is not a merge gate and has
not been run as part of the local validation reported here.

With a suitable compiler and standard library:

```bash
cmake -B build-cxx26 -DOSAL_BACKEND=LINUX \
    -DCMAKE_CXX_STANDARD=26 -DMICROSAL_BUILD_TESTS=ON
cmake --build build-cxx26 --parallel
ctest --test-dir build-cxx26 --output-on-failure
```

Select the compiler with `CC`/`CXX` if it is not the host default. These local
commands alone do not require the feature macro; check it as the CI probe does
before claiming the native container path was exercised.

### Running the NuttX suite

The NuttX test app lives in `tests/nuttx/`.  It is designed to be placed
(or symlinked) into `nuttx-apps/testing/microsal_test/` of a NuttX workspace:

The `sim/nsh` test build also needs NuttX's toolchain C++ runtime enabled.
Without those config options, the final link fails on standard C++ runtime
symbols such as `__cxa_guard_*`, `std::nothrow`, and `operator new/delete`.

```bash
git clone https://github.com/apache/nuttx.git
git clone https://github.com/apache/nuttx-apps.git
ln -s /path/to/micrOSAL/tests/nuttx nuttx-apps/testing/microsal_test

# Download doctest single-header into the vendor directory
mkdir -p nuttx-apps/testing/microsal_test/vendor/doctest/doctest
wget https://github.com/doctest/doctest/releases/download/v2.4.11/doctest.h \
    -O nuttx-apps/testing/microsal_test/vendor/doctest/doctest/doctest.h

# Configure and build
cd nuttx
cmake -B build -DBOARD_CONFIG=sim/nsh -DNUTTX_APPS_DIR=../nuttx-apps
cat >> build/.config <<'EOF'
CONFIG_TESTING_MICROSAL_TEST=y
CONFIG_SCHED_LPWORK=y
CONFIG_HAVE_CXX=y
CONFIG_LIBCXXTOOLCHAIN=y
CONFIG_LIBSUPCXX_TOOLCHAIN=y
CONFIG_CXX_STANDARD="gnu++20"
EOF
cmake -S . -B build -DBOARD_CONFIG=sim/nsh -DNUTTX_APPS_DIR=../nuttx-apps
cmake --build build -j$(nproc)

# Run — feed the test command to NSH
printf 'microsal_test\nexit\n' | ./build/nuttx
```

---

## Primitive coverage matrix

Legend:

- ✅ Test file exists, happy-path covered
- ⚠️ Partial — some cases missing (see notes)
- ❌ Not tested

| Primitive | Test file | Status | Notable gaps |
| --- | --- | --- | --- |
| Clock functions | `test_clock.cpp` | ✅ | Monotonic/system clocks, ticks, tick period and capability-gated high-resolution clock |
| `microsal::mutex` | `test_mutex.cpp` | ✅ | `try_lock_for` timeout path not tested |
| `microsal::semaphore` | `test_semaphore.cpp`, `test_embedded_adapters.cpp` | ✅ | Bounded permits and empty waits; Zephyr timer ISR verifies binary overflow in simulation |
| `microsal::thread` | `test_thread.cpp` | ✅ | Capability-gated identity, priority, affinity, current-CPU, execution-time and stack-watermark queries; FreeRTOS and Zephyr also check worker introspection. Native affinity mutation lacks CI coverage; embOS task events and join run only in the local QEMU harness |
| `microsal::queue` | `test_queue.cpp` | ⚠️ | Full detection and `try_send()` failure on a full queue are covered; true ISR-context `send_isr` / `receive_isr` coverage is still missing |
| `microsal::mailbox` | `test_mailbox.cpp` | ✅ | Hosted suite plus FreeRTOS, NuttX, and Zephyr backend suites cover single-slot send/receive, full detection, aliases, and cross-thread handoff |
| `microsal::timer` | `test_timer.cpp` | ✅ | One-shot and periodic both covered |
| `microsal::event_flags` | `test_event_flags.cpp` | ⚠️ | Hosted suite covers `wait_any`/`wait_all` timeout, `clear_on_exit`, support/unsupported `set_isr`, cross-thread signalling, and repeated timeout-then-signal reuse cycles; real ISR-context backend coverage is still limited |
| `microsal::wait_set` | `test_wait_set.cpp` | ✅ | Linux epoll path covered; unsupported native-only path asserted on Zephyr; PX5 native wait-set still lacks CI coverage |
| `microsal::condvar` | `test_condvar.cpp` | ✅ | `wait_for` timeout, predicate waits, cross-thread notify, and repeated late-notify reuse cycles covered |
| `microsal::work_queue` | `test_work_queue.cpp` | ✅ | Full-ring flush, side-effect-free polls, cancellation during flush, concurrent waiters and sequence rollover |
| `microsal::delayable_work` | `test_delayable_work.cpp` | ✅ | Hosted schedule/reschedule/cancel/flush; FreeRTOS and Zephyr UP schedule and flush; Zephyr SMP rejects creation |
| `microsal::notification<Slots>` | `test_notification.cpp` | ✅ | Shared overwrite, no-overwrite, set-bits, increment, wait and slot isolation checks |
| `microsal::object_wait_set` | `test_object_wait_set.cpp` | ✅ | Hosted polling, registration/removal and timeout; shared queue readiness and cancellation; Zephyr notification readiness |
| `microsal::stream_buffer` | `test_stream_buffer.cpp` | ✅ | Thresholds, cross-thread blocking, task-context ISR entry points and Zephyr timer ISR send |
| `microsal::message_buffer` | `test_message_buffer.cpp` | ⚠️ | Hosted truncation on undersized receive; no interrupt-context coverage |
| `microsal::rwlock` | `test_rwlock.cpp` | ✅ | RAII guards, concurrent readers, timed-lock success+timeout covered on both Linux and Zephyr |
| `microsal::spinlock` | `test_spinlock.cpp` | ✅ | Hosted suite covers support-flag plumbing and unsupported-path semantics on Linux; Zephyr backend suite covers native construction, lock/unlock, and try_lock |
| `microsal::barrier` | `test_barrier.cpp` | ✅ | Hosted suite covers invalid count, count-1 immediate release, two-thread rendezvous, and serial-thread identification; FreeRTOS and Zephyr backend suites cover the shared emulated barrier path |
| `microsal::memory_pool` | `test_memory_pool.cpp` | ✅ | Exhaustion, `allocate_for` timeout, cross-thread unblock covered |
| `microsal::ring_buffer` | `test_ring_buffer.cpp` | ✅ | Wrap-around, SPSC producer/consumer stress, capacity-1 covered |
| `microsal::thread_local_data` | `test_thread_local_data.cpp` | ✅ | Per-thread isolation, key reuse, key exhaustion covered |
| `result` / `error_code` | `test_result.cpp` | ✅ | All error codes and comparison operators covered |
| C API (`osal_c.h`) | `test_c_api.cpp` | ⚠️ | C11 compilation, shared queue status codes, hosted and Zephyr notification and delayed-work cases; no C ISR-context coverage |
| Integration (multi-primitive) | `test_integration.cpp` | ⚠️ | Producer/consumer with queue+semaphore; no rwlock or memory_pool integration |
| Thread task notification | `test_thread.cpp`, `tests/task_notify_contract.hpp` | ⚠️ | Unsupported on Linux; shared overwrite/pending/mask contract on the FreeRTOS simulator and the embOS QEMU harness (not CI); embOS harness also covers ISR posts and application task-event isolation |
| `microsal::osal_bus` | `tests/bus/test_osal_signal_backends.cpp` | ✅ | Hosted generic, delegated and Zephyr-tagged channels; native Zephyr `k_msgq` channel |
| `microsal::osal_signal` | `tests/bus/test_osal_signal_lcd.cpp`, `tests/bus/test_osal_signal_backends.cpp` | ✅ | Subscribe/unsubscribe, fan-out, FIFO ordering, full-queue drop semantics, delegated backend compilation, and native Zephyr pub/sub publish/receive are covered |
| `microsal::osal_signal_premium` | `tests/bus/test_osal_signal_premium.cpp`, `tests/bus/test_osal_signal_backends.cpp`, `tests/bus/test_owned_pubsub.cpp` | ✅ | Mock/Zephyr observers, value-copy publication, typed registry routing and separate owned-loan transport |

---

## Zephyr test suite (`tests/zephyr/src/`)

127 test cases across 29 ztest suites in `main.cpp` and `portable_features.cpp`.
The current suite includes mailbox,
notification, delayable-work, object-wait-set, native Zephyr spinlocks,
shared-emulated barriers, expanded C API coverage, thread
stack-watermark queries (with `CONFIG_INIT_STACKS=y` and
`CONFIG_THREAD_STACK_INFO=y`), thread introspection queries,
high-resolution clock coverage, and native Zephyr bus-layer coverage.

- **`native_sim`** (Zephyr **v3.7.0 LTS**) and **`native_sim/native`**
  (Zephyr **v4.5.0**) — isolated checkouts of both release tags are built with
  the host GCC 13.3 toolchain and C++20 locally.
  Each native CI lane runs separate blocking builds at 32,768 Hz and with
  15 preemptive priorities. CI verifies each generated `.config` before
  execution, independently of the advisory Twister sweep.
  The single-CPU runs skip the test for unsupported timer reclamation.
- **`qemu_x86_64`** (Zephyr **v4.5.0**, two-CPU SMP) — CI stops QEMU on the
  final ztest verdict. A failure or a missing verdict fails the job.
  The local run used the GNU cross-compiler from SDK 0.17.4 with TLS enabled,
  not CI's SDK 1.0.1. It skipped delayed-work scheduling and passed the
  unsupported-timer reclamation test.
- **`nrf52840dk/nrf52840`** (**Renode**) — CI targets v3.7.0 LTS and v4.5.0.
  The image-size artifact uses `nrf52840dk_nrf52840` because GitHub Actions
  does not allow `/` in artifact names.

| ztest suite | Cases | What is covered |
| --- | --- | --- |
| `osal_clock` | 3 | Monotonic clock positive, tick counter non-negative, high-resolution clock support/resolution plumbing |
| `osal_mutex` | 6 | Construction, lock/unlock, try_lock, recursive, config, lock_guard |
| `osal_semaphore` | 7 | Binary, counting, initial count, config, `take_for` timeout, native-tick timeout duration |
| `osal_queue` | 5 | Construction, starts empty, send/receive, FIFO order, full detection |
| `osal_bus_layer` | 5 | Native `osal_bus` send/receive, native `osal_signal` publish/receive, stale-message cleanup on slot reuse, premium observer subscribe/unsubscribe + publish fan-out, and Zephyr capability traits |
| `osal_mailbox` | 4 | Construction, single-slot send/receive, alias/full detection, cross-thread handoff |
| `osal_thread` | 7 | Default invalid, create+join, rejected detach preserves joinability, yield, `sleep_for` elapsed check, current/target stack-watermark queries, current/worker introspection queries |
| `osal_timer` | 6 | Construction, one-shot fires once, periodic fires ≥2×, config, period changes preserve one-shot and restart behavior |
| `osal_event_flags` | 4 | Construction, set+get, clear, `wait_any` immediate |
| `osal_isr_context` | 1 | Timer-expiry ISR checks bounded semaphore give, sets event flags and sends stream data |
| `osal_condvar` | 4 | Construction, notify-only, cross-thread wait+notify, `wait_for` timeout |
| `osal_work_queue` | 6 | Construction, submit+flush, config, cancellation retains running slots, timed-out and stale-marker flush isolation |
| `osal_delayable_work` | 2 | Schedule+flush delayed dispatch or safe rejection on SMP |
| `osal_barrier` | 2 | Count-1 immediate release and two-thread rendezvous through the shared emulation layer |
| `osal_memory_pool` | 2 | Alloc/free round-trip + count, config construction |
| `osal_rwlock` | 5 | Basic lock/unlock, concurrent readers, `write_lock_for`, RAII guards |
| `osal_spinlock` | 2 | Native construction plus lock/unlock/try_lock on Zephyr |
| `osal_stream_buffer` | 8 | Construction, send/receive, empty receive = 0, reset, `send_isr`/`receive_isr` round-trip, `receive_isr` empty = 0, trigger-level below/at threshold |
| `osal_message_buffer` | 4 | Construction, send/receive, FIFO ordering, reset |
| `osal_notification` | 2 | notify/wait round-trip, action semantics |
| `osal_object_wait_set` | 2 | queue readiness, notification clear-on-exit |
| `osal_c_api` | 7 | Mutex, semaphore, config construction, stream\_buffer, message\_buffer, notification, and delayable-work C round-trips |
| `osal_integration` | 4 | Cross-thread: semaphore signal, event\_flags set, stream\_buffer, message\_buffer |
| `osal_ring_buffer` | 6 | Construction, push/pop, FIFO order, full detection, peek, reset |
| `osal_thread_local_data` | 4 | Construction, initial nullptr, set/get, per-thread isolation |
| `osal_wait_set` | 3 | Valid in emulated mode, `add` → `not_supported`, `wait` → `not_supported` |
| `osal_irq_mask_guard` | 2 | Construction and nested interrupt-mask scopes |
| `osal_pools` | 2 | Concurrent construction reserves distinct pool slots; mutex-pool exhaustion and recovery |
| `osal_portable_features` | 12 | Shared conformance checks described above |

**Not covered** by the Zephyr suite: `result`/`error_code` smoke test,
contended mutex timeout, and physical interrupt execution.

---

## FreeRTOS test suite (`tests/freertos/src/`)

Built with CMake + FreeRTOS-Kernel v11 (GCC/POSIX simulation port).
Runs as a standard Linux process via CTest — no emulator required.
FreeRTOS-Kernel and doctest are fetched automatically by FetchContent. The
combined suite registers 72 doctest cases across `main.cpp` and
`portable_features.cpp`; both static and dynamic allocation modes pass.

| Primitive | Cases | What is covered |
| --- | --- | --- |
| `microsal::mutex` | 7 | construction, lock/unlock, recursion, try_lock, contention, timeout, lock_guard |
| `microsal::semaphore` | 5 | binary give/take, counting, overflow, timeout, cross-thread signal |
| `microsal::queue` | 3 | send/receive, FIFO order, full detection |
| `microsal::mailbox` | 4 | construction, single-slot send/receive, alias/full detection, cross-thread handoff |
| `microsal::timer` | 7 | one-shot and periodic expiry, callback fences, period changes, deletion and storage reuse |
| `microsal::event_flags` | 5 | set+get, reserved masks, timer queue saturation/recovery, wait_any immediate, cross-thread set |
| `microsal::stream_buffer` | 5 | construction and round-trip, pool exhaustion/recovery, full rejection, reset, `send_isr`/`receive_isr` |
| `microsal::message_buffer` | 2 | send/receive, FIFO order |
| `microsal::ring_buffer` | 1 | push/pop FIFO (header-only, backend-independent) |
| `microsal::thread` | 7 | create, join, detach, storage reuse, sleep, task notifications, stack watermark and introspection |
| `microsal::condvar` | 1 | cross-thread wait+notify |
| `microsal::barrier` | 1 | two-thread rendezvous through the shared emulated barrier |
| `microsal::notification<Slots>` | 2 | portable notification round-trip and action semantics |
| `microsal::object_wait_set` | 1 | queue readiness through the portable polling multiplexer |
| `microsal::thread_local_data` | 1 | per-thread isolation |
| `microsal::memory_pool` | 2 | alloc/free, exhaustion → nullptr |
| `result`/`error_code` | 1 | ok vs error, code() accessor |
| `microsal::irq_mask_guard` | 2 | construction and nesting |
| `microsal::delayable_work` | 1 | schedule and flush |
| Pool churn and POSIX cancellation | 2 | concurrent control reuse and condition-wait cleanup |
| Portable features | 12 | Shared conformance checks described above |

**Notable gaps:** the POSIX simulator invokes ISR entry points from task context.
The event test suspends scheduling and fills the timer command queue to check
submission failure and recovery; this does not test physical interrupts.

---

## NuttX test suite (`tests/nuttx/src/main.cpp`)

Built as a NuttX builtin application and run inside the NuttX `sim/nsh`
simulator (x86-64 Linux process).  The NuttX RTOS and its apps are cloned from
the latest `apache/nuttx` and `apache/nuttx-apps` main branches.

The suite source contains 35 test cases including four mailbox checks.  The
last recorded runtime rerun passed **35/35** on `sim/nsh` with kernel `e2f3950d` and apps `e4b84b2`.

| Primitive | Cases | What is covered |
| --- | --- | --- |
| `microsal::mutex` | 4 | lock/unlock, try_lock, lock_guard, timed-lock timeout |
| `microsal::semaphore` | 4 | binary give/take, counting, take_for timeout, cross-thread signal |
| `microsal::queue` | 2 | FIFO send/receive, full detection |
| `microsal::mailbox` | 4 | construction, single-slot send/receive, alias/full detection, cross-thread handoff |
| `microsal::timer` and delayed work | 5 | one-shot, periodic, restart and reuse, delayed dispatch, in-flight close retry |
| `microsal::work_queue` | 2 | slot recycling, drain and cancellation during execution |
| `microsal::condvar` | 2 | cross-thread wait+notify, wait_for timeout |
| `microsal::rwlock` | 2 | basic read/write lock, write_guard RAII |
| `microsal::stream_buffer` | 2 | basic send/receive, reset |
| `microsal::message_buffer` | 1 | FIFO send/receive |
| `microsal::ring_buffer` | 1 | push/pop FIFO |
| `microsal::thread` | 2 | create+join, sleep_for elapsed |
| `microsal::thread_local_data` | 1 | per-thread isolation |
| `microsal::memory_pool` | 2 | alloc/free, try_allocate → nullptr on exhaustion |
| `result`/`error_code` | 1 | ok vs error distinguishable |

---

## Remaining gaps

The shared suite is not exhaustive across every primitive, failure mode or
backend. Physical interrupt execution, overload and recovery under target
scheduling, and board-level timing and memory measurements still require
[target qualification](RELEASE_CONTRACT.md). A hosted call
to an ISR entry point is not interrupt-context evidence.

---

## How to add a test

1. Create `tests/test_<primitive>.cpp` following the pattern in existing files (doctest `TEST_CASE` / `SUBCASE`).
2. Add `osal_add_test(test_<primitive>  test_<primitive>.cpp)` to `tests/CMakeLists.txt`.
3. Rebuild: `cmake --build build -j$(nproc) && ctest --test-dir build --output-on-failure`.
4. Update this table.
