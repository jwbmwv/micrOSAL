# MicrOSAL — Test Coverage

This document catalogues what is and is not tested. It is updated manually
whenever tests or CI configurations change. The repository has these suites
and target checks:

- **Hosted/doctest suite** — core primitive and bus test binaries built with CMake, run via CTest; this includes the
  three bus/pubsub executables under `tests/bus/` and is used in CI for Linux, POSIX, Bare-metal,
  RTEMS, and INTEGRITY backend validation.
- **FreeRTOS/doctest suite** — single `tests/freertos/src/main.cpp`, built with CMake, run via
  CTest; uses the FreeRTOS-Kernel v11 POSIX simulation port (runs as a Linux process, no emulator
  required).
- **FreeRTOS Cortex-M4F cross-build** — `tests/freertos/arm_target/` builds the
  pinned FreeRTOS v11.1.0 kernel and MicrOSAL backend with GCC's `GCC_ARM_CM4F`
  port and dynamic allocation disabled. This validates target compilation, not
  a linked application or runtime behavior.
- **ThreadX/doctest suite** — `tests/threadx/src/main.cpp`, built with CMake
  against a pinned ThreadX v6.4.2 SDK and its Linux/GNU port; the full adapter
  and C bridge are compiled, linked to the real kernel, and exercised under its
  scheduler.
- **NuttX/doctest suite** — `tests/nuttx/src/main.cpp` built as a NuttX builtin application;
  runs inside the NuttX sim/nsh simulator on x86-64 Linux.
- **Zephyr/ztest suite** — `tests/zephyr/src/main.cpp` and `portable_features.cpp`, built with Twister or `west build`;
  targets the Zephyr backend on `native_sim` (Linux process), `qemu_x86_64`
  (two-CPU SMP), and `nrf52840dk/nrf52840` (Renode SoC simulation).
- The Zephyr suite calls event-flag and stream-buffer ISR APIs from a kernel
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
- **Bus add-on suite** — the three `tests/bus/` binaries also run in the hosted
  Linux matrix and the independent `bus-test` CI job.

---

## Correctness conformance additions

- Linux/POSIX backend conformance and shared-emulation concurrency regressions
  exercise the hardened synchronization, timeout, and buffer contracts.
- Portable adapter tests check exact byte copies with guard bytes, bounded
  queue capacity, non-destructive unsupported peek, and persistent event bits.
- Linux delayed-work fault injection exercises failed timer stop/close, rejected stale
  expiry, dispatch-error consumption, failed pub/sub backing queues, and receiver
  slot retention through both C++ and C helper surfaces. C++ close timeout/retry,
  destructor draining, and fail-fast cleanup are covered. Stop-callback tests
  verify fail-fast persistent unregister errors and late-registration cleanup.
- The first README C++ example is extracted and compiled by the Linux/POSIX
  build, then executed as a test.
- An installed-package consumer independently configures, builds, and executes
  both canonical `MicrOSAL::OSAL` and legacy `MicrOSAL::microsal` targets.
- Wait-set tests own pipes rather than assuming stdin is epoll-compatible.
- Standalone configuration rejects version drift across the public header,
  CMake project, and Doxyfile. A hosted CTest script exercises matching,
  mismatched, missing/malformed, duplicate, and quoted declarations using
  isolated generated fixtures.

Conformance and concurrency tests are regression evidence. Host threads and
injected callbacks alone do not establish ISR, SMP, or hardware timing behavior.
The Zephyr timer callback test checks kernel-reported interrupt context in
simulation; it is not physical-board ISR evidence.
The current runner output is authoritative for case/binary counts; historical
counts below describe previously recorded runs. The current Linux, POSIX,
hosted RTEMS, INTEGRITY, and bare-metal counts below were refreshed with the
0.1.2 source. The Linux suite also passes in C++23 mode. C++26 library-specific
features are covered by a new advisory CI configuration, not a recorded local
pass: the local standard library lacks `std::inplace_vector`.

### FreeRTOS simulation root cause and regression

The pool-churn regression exposed a critical-section nesting underflow and
unsafe native task-storage reuse; both are fixed without removing competing
tasks. A separate V11.1.0 GCC/POSIX cancellation race abandoned the event mutex
when a cancelled condition waiter reacquired it. The Linux simulator target
now installs standard POSIX cancellation cleanup through linker wrappers, with
success, timeout, invalid-argument and cancellation behavior verified.

Static and dynamic allocations each passed 30 focused stress repetitions and
10 full-suite repetitions with the hook enabled (57 cases / 1295 assertions per
full suite); freshly configured default targets also passed 10 full suites each.
With the original seven portable-feature cases added, both allocation modes passed
**64 cases / 1378 assertions** and another 10 full-suite repetitions each.
This is repeatability evidence for the hosted simulator, not board/ISR timing
sign-off. The case remains enabled. Other V11.1.0 POSIX integrations need the
same cleanup or an upstream kernel fix.

Reproduce using an independently configured FreeRTOS build:

```bash
ctest --test-dir build-freertos --output-on-failure --repeat until-fail:10
timeout 8s build-freertos/test_freertos --test-case='*pools*'

# Dynamic-allocation variant
cmake -B build-freertos-dynamic tests/freertos \
    -DCMAKE_BUILD_TYPE=Debug \
    -DOSAL_FREERTOS_TEST_DYNAMIC_ALLOC=ON
cmake --build build-freertos-dynamic --parallel
ctest --test-dir build-freertos-dynamic --output-on-failure
```

## Backend under test

### Portable extensions (introduced in 0.1.0)

The registered binaries cover owned-loan identity/no-copy fanout and release,
typed registry dispatch/unregister/cycle handling, bounded stop callbacks,
lost-wakeup/cancellation races, native semaphore wake fault injection, checked
initialization/close failures and ownership retention, mutex inheritance and
robust recovery, and actual diagnostics. Lifecycle fault injection wraps
creation/destruction rather than inferring error preservation from `valid()`.

The historical 0.2.1 C++20 regression runs covered Linux and POSIX with
diagnostics AUTO, FreeRTOS V11.1.0 in both allocation modes and both pinned
Zephyr releases. Those runs exercised the same matched-event, poll, timeout,
write-rejection, trigger and ring-wrap checks; they do not validate the new
0.3.0 delayed-work capability gate or C++ layout. The backend table below
records the latest available evidence and remaining qualification gaps.
Previously recorded bare-metal, RTEMS, and INTEGRITY runs each passed **34/34** hosted binaries. Installed-package
validation now requests version `0.3.0` and checks that the 0.3 ABI rejects a `0.2`
request. These portable/hosted results do not certify unprovisioned native
SDKs, real ISR notification, SMP reclamation, or hardware real-time behavior.

Bare-metal explicitly rejects event-driven native waiting: its timed semaphore
operation spins rather than providing a native blocking wake. Cancellation and
polling remain available. Native SDK-independent header policy checks cover all
17 backend selectors; they do not compile the corresponding native adapter
sources.

Both native simulators now execute the shared checks in
[`portable_feature_checks.hpp`](../tests/portable_feature_checks.hpp), registered
through their own doctest/ztest translation units. Seven cases per simulator
verify immovable-payload loan fanout and identical addresses, exact pool
occupancy/exhaustion/release statistics, typed routing and stale IDs, checked
stop/callback lifecycle, cross-task readiness/cancellation wakeups, multi-object
readiness IDs without consuming data, inheritance policy, checked guards and
resource counters. Thread checks also exercise invalid native stacks and
duplicate creation without losing ownership.

The hosted core strict clang-tidy slice and native test analysis pass. Zephyr
analysis uses an analysis-only compile database mapping GCC
`-fno-freestanding` to Clang `-fhosted` and omitting GCC's
`-fno-reorder-functions`; SDK/build compilation is unchanged. The Zephyr
backend still has existing style/header-cycle warnings, not new errors from
these checks. The nRF Connect extension cannot resolve this build's toolchain
metadata, so native-simulator validation uses its configured SDK/toolchain
environment directly.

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

Eleven configurations are covered by automated builds or runtime suites:

| Backend | Test suite | Emulator / runner | Coverage |
| --- | --- | --- | --- |
| Linux | CMake / CTest (doctest + scripts) | None (native process) | ✅ 45/45; C++20 AUTO |
| POSIX | CMake / CTest (doctest + scripts) | None (native process) | ✅ 43/43; C++20 AUTO |
| Bare-metal | CMake / CTest (doctest) | Native process with hosted self-tick/context helper | ✅ 34/34; production threads unsupported |
| RTEMS | CMake / CTest (doctest) | Hosted POSIX profile; no RTEMS SDK | ✅ 34/34 hosted regressions only |
| INTEGRITY | CMake / CTest (doctest) | Hosted POSIX profile; no INTEGRITY SDK | ✅ 34/34 hosted regressions only |
| FreeRTOS v11 | CMake / CTest (doctest); GCC_ARM_CM4F cross-build | POSIX simulator; Cortex-M4F target compiler | ✅ 68/68 in each simulator allocation mode; target build configured in CI, compile-only |
| ThreadX v6.4.2 | CMake / CTest (doctest) | Real SDK Linux/GNU simulation port | ✅ 9 focused cases / 409 assertions locally; CI job configured |
| NuttX (main / sim:nsh) | NuttX builtin app (printf framework) | NuttX sim/nsh on x86-64 | ✅ in CI; **30/30 pass** last recorded rerun |
| Zephyr (`native_sim`) | CMake / ztest | Native Linux process | ✅ v3.7.0 and v4.5.0 in CI. Targeted ISR and mutex-pool tests pass locally on NCS 3.4.1 / Zephyr 4.4.2; a full local rerun aborted at `osal_condvar.test_wait_for_timeout` |
| Zephyr (`qemu_x86_64`) | CMake / ztest | QEMU x86_64, two virtual CPUs / SMP | v4.5.0: 122 passed, 1 expected skip locally; [CI passed and stopped QEMU after the ztest verdict](https://github.com/jwbmwv/micrOSAL/actions/runs/49726030168/job/153180641733) |
| Zephyr (`nrf52840dk`) | west build / Twister (ztest + Renode) | Renode SoC simulation | v3.7.0 LTS and v4.5.0: 122 passed each before [CI failed on artifact upload](https://github.com/jwbmwv/micrOSAL/actions/runs/49696067536). Physical hardware not tested |
| Zephyr M0+ (`nucleo_l073rz`) | west build | Compile/link only | CI build check; no runtime evidence |
| PX5 / VxWorks / Micrium / ChibiOS / embOS / CMSIS-RTOS{,2} / QNX | External SDK or BSP integration | External SDK, BSP, simulator, or non-hosted toolchain/environment required | ❌ Not on GitHub-hosted CI |

For each Renode Zephyr image, CI also uploads the `size -A` section report
from the linked Cortex-M4F test ELF. A local nRF52840 build using NCS v3.4.1 /
Zephyr 4.4.2 reported 134,992 B FLASH and 85,516 B RAM. These figures measure
the test application plus the Zephyr kernel and SDK, not an OSAL-only size
delta or the integrating application's final linker map. FreeRTOS has a
static target cross-build but does not yet produce a board-linked image-size
report.

GitHub-hosted CI does not attempt to build these external-integration backends
because the required SDK/header sets, BSPs, simulators, or toolchains are not
available on Ubuntu runners. Their integration contracts are still documented,
but validating them requires the corresponding integration environments. Some
of these backends are open source upstream; the current gap is environment
availability, not licensing alone.

### Simulator options evaluated

- **ChibiOS Linux simulator:** a possible hosted route, but the current backend
  directly consumes ChibiOS kernel APIs from `<ch.h>` and the repository has no
  pinned ChibiOS simulator/test application. Defer a CI lane until the kernel,
  simulator port, configuration, and test harness can be reproduced from a
  clean runner.
- **CMSIS-RTOS2 with RTX5 on QEMU:** a possible target, but the current backend
  consumes `cmsis_os2.h` and there is no pinned CMSIS/RTX5 package, board
  startup/linker configuration, or QEMU application in the repository. A CPU
  emulator alone would not validate that OS integration. Defer until that
  complete build-and-run environment is reproducible.
- **Cortex-M0+:** Zephyr v4.5.0 supports the `nucleo_l073rz` target, but this
  phase only builds and links a minimal app. No compatible simulator is
  currently configured here, so this is compile evidence only.

Hosted bare-metal validation uses a test-only single-process helper that drives
the bare-metal tick source and cooperative contexts for the doctest binaries.
Production bare-metal builds still require the application to call
`osal_baremetal_tick()` or `osal_baremetal_tick_with_timers()` from the target's
timer interrupt path.

### Running the Zephyr suite

The CI release baselines are **v3.7.0 LTS** (SDK **0.16.8**) and **v4.5.0**
(SDK **1.0.1**); v4.5.0 replaces v4.4.0, including the advisory native Twister
discovery sweep. Zephyr v4.5 requires CMake **3.28+** and Python **3.12+**.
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
    -DCMAKE_CXX_STANDARD=23 -DOSAL_REQUIRE_STD_EXPECTED=ON -DOSAL_BUILD_TESTS=ON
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
```

### Running the ThreadX SDK suite

The self-contained build fetches ThreadX v6.4.2 at commit
`06dabb0ad0403f59889ce85eeb3d48dbd9d3759b` and uses its upstream Linux/GNU port.
On a Linux host with a C/C++ toolchain, CMake, Git, and pthreads:

```bash
cmake -S tests/threadx -B build-threadx -DCMAKE_BUILD_TYPE=Debug
cmake --build build-threadx --parallel
ctest --test-dir build-threadx --output-on-failure --timeout 30
```

Nine focused cases cover exact odd-sized queue copies and guard bytes,
non-destructive unsupported peek, bounded semaphores, mutex lifecycle, native
thread argument-pointer integrity and pool-slot reuse, stop-callback lifecycle,
timer expiry, and retained ownership after unsupported started-timer reclamation.
Cross-task readiness and cancellation each run ten handshakes per invocation,
reusing the shared portable wait-worker check. In-flight callback close verifies
timeout/retry and that another task can acquire source metadata while unregister
waits. Finite semaphore and contended-mutex waits must return timeout only after
the requested native ticks. Exhausting native semaphore slots must preserve
existing objects, reject initialization explicitly, and recover after release.
Thread completion is acknowledged before calling ThreadX join, which terminates
the task and must not be used as evidence that its work completed.
The suite passed ten consecutive local runs. Its first SDK build exposed a
pointer-to-32-bit-`ULONG` truncation in thread creation; the adapter now passes a
bounded context index through a correctly typed ThreadX entry thunk.

This compiles the complete adapter against actual SDK headers, unlike the
selector-only checks. It is still a narrow simulator suite, not full primitive
conformance or hardware/ISR/SMP certification. The upstream Linux port uses
pthreads and attempts FIFO scheduling; host permissions and scheduling policy
affect timing, so these checks make no real-time claims. Started timer slots
remain intentionally non-reclaimable.

Strict analysis passes for the new native test translation unit and changed
adapter lines. Full ThreadX SDK-backend clang-tidy still reports 11 pre-existing
padding, narrowing, style, and declaration-name findings; these are left
unchanged rather than folded into the validation work.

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
    -DCMAKE_CXX_STANDARD=26 -DOSAL_BUILD_TESTS=ON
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
| `osal::clock` | `test_clock.cpp` | ✅ | Hosted and POSIX suites cover monotonic/system/tick plus capability-gated `high_resolution_clock` plumbing; `osal_clock_tick_period_us` is still not asserted |
| `osal::mutex` | `test_mutex.cpp` | ✅ | `try_lock_for` timeout path not tested |
| `osal::semaphore` | `test_semaphore.cpp` | ⚠️ | `give_isr` / `take_isr` not called |
| `osal::thread` | `test_thread.cpp` | ✅ | Hosted suite now covers capability-gated identity, priority, affinity, current-CPU, execution-time, and stack-watermark queries; FreeRTOS backend suite covers task-notification round-trip plus stack-watermark and identity/priority introspection; Zephyr backend suite covers stack-watermark plus current/worker introspection. Native affinity mutation and embOS task events still lack CI coverage |
| `osal::queue` | `test_queue.cpp` | ⚠️ | Full detection and `try_send()` failure on a full queue are covered; true ISR-context `send_isr` / `receive_isr` coverage is still missing |
| `osal::mailbox` | `test_mailbox.cpp` | ✅ | Hosted suite plus FreeRTOS, NuttX, and Zephyr backend suites cover single-slot send/receive, full detection, aliases, and cross-thread handoff |
| `osal::timer` | `test_timer.cpp` | ✅ | One-shot and periodic both covered |
| `osal::event_flags` | `test_event_flags.cpp` | ⚠️ | Hosted suite covers `wait_any`/`wait_all` timeout, `clear_on_exit`, support/unsupported `set_isr`, cross-thread signalling, and repeated timeout-then-signal reuse cycles; real ISR-context backend coverage is still limited |
| `osal::wait_set` | `test_wait_set.cpp` | ✅ | Linux epoll path covered; unsupported native-only path asserted on Zephyr; PX5 native wait-set still lacks CI coverage |
| `osal::condvar` | `test_condvar.cpp` | ✅ | `wait_for` timeout, predicate waits, cross-thread notify, and repeated late-notify reuse cycles covered |
| `osal::work_queue` | `test_work_queue.cpp` | ✅ | Zero-depth rejection, overflow, cancel-all, unsupported `submit_from_isr`, and concurrent flush-frontier behaviour covered |
| `osal::delayable_work` | `test_delayable_work.cpp` | ✅ | Hosted path covers schedule/reschedule/cancel/flush; FreeRTOS suite covers schedule+flush; Zephyr `native_sim` rerun now passes the delayable-work case too |
| `osal::notification<Slots>` | `test_notification.cpp` | ✅ | Hosted emulation covers overwrite, no-overwrite, set-bits, increment, wait, and slot isolation; FreeRTOS suite covers round-trip and action semantics; Zephyr `native_sim` rerun now passes the equivalent notification cases |
| `osal::object_wait_set` | `test_object_wait_set.cpp` | ✅ | Hosted polling path covers queue, event_flags, notification, delayable_work, remove, and timeout; FreeRTOS suite covers queue readiness; Zephyr `native_sim` rerun now passes queue and notification cases |
| `osal::stream_buffer` | `test_stream_buffer.cpp` | ✅ | `send_isr`/`receive_isr` called from task context; trigger-level 1 and 4 tested; cross-thread blocking send/receive covered |
| `osal::message_buffer` | `test_message_buffer.cpp` | ⚠️ | ISR send/receive not tested; oversized-message truncation not tested |
| `osal::rwlock` | `test_rwlock.cpp` | ✅ | RAII guards, concurrent readers, timed-lock success+timeout covered on both Linux and Zephyr |
| `osal::spinlock` | `test_spinlock.cpp` | ✅ | Hosted suite covers support-flag plumbing and unsupported-path semantics on Linux; Zephyr backend suite covers native construction, lock/unlock, and try_lock |
| `osal::barrier` | `test_barrier.cpp` | ✅ | Hosted suite covers invalid count, count-1 immediate release, two-thread rendezvous, and serial-thread identification; FreeRTOS and Zephyr backend suites cover the shared emulated barrier path |
| `osal::memory_pool` | `test_memory_pool.cpp` | ✅ | Exhaustion, `allocate_for` timeout, cross-thread unblock covered |
| `osal::ring_buffer` | `test_ring_buffer.cpp` | ✅ | Wrap-around, SPSC producer/consumer stress, capacity-1 covered |
| `osal::thread_local_data` | `test_thread_local_data.cpp` | ✅ | Per-thread isolation, key reuse, key exhaustion covered |
| `result` / `error_code` | `test_result.cpp` | ✅ | All error codes and comparison operators covered |
| C API (`osal_c.h`) | `test_c_api.cpp` | ⚠️ | C11 compilation verified; hosted tests cover notification and delayable_work; Zephyr `native_sim` rerun also passes the C notification and C delayable-work round-trips; ISR variants still not called from C |
| Integration (multi-primitive) | `test_integration.cpp` | ⚠️ | Producer/consumer with queue+semaphore; no rwlock or memory_pool integration |
| Thread task notification | `test_thread.cpp` | ⚠️ | Unsupported path verified on Linux; native `xTaskNotify` round-trip now covered in the FreeRTOS suite; embOS task-event coverage still needs a licensed SDK environment |
| `osal::osal_bus` | `tests/bus/test_osal_signal_backends.cpp` | ✅ | Hosted generic, delegated, and Zephyr-tagged point-to-point channel behavior is covered; the Zephyr ztest suite now also covers the native `k_msgq` channel path |
| `osal::osal_signal` | `tests/bus/test_osal_signal_lcd.cpp`, `tests/bus/test_osal_signal_backends.cpp` | ✅ | Subscribe/unsubscribe, fan-out, FIFO ordering, full-queue drop semantics, delegated backend compilation, and native Zephyr pub/sub publish/receive are covered |
| `osal::osal_signal_premium` | `tests/bus/test_osal_signal_premium.cpp`, `tests/bus/test_osal_signal_backends.cpp`, `tests/bus/test_owned_pubsub.cpp` | ✅ | Mock/Zephyr observers, copying raw-pointer overload, typed registry routing and separate owned-loan transport |

---

## Zephyr test suite (`tests/zephyr/src/`)

123 test cases across 29 ztest suites in `main.cpp` and `portable_features.cpp`.
The current suite includes mailbox,
notification, delayable-work, object-wait-set, native Zephyr spinlocks,
shared-emulated barriers, expanded C API coverage, thread
stack-watermark queries (with `CONFIG_INIT_STACKS=y` and
`CONFIG_THREAD_STACK_INFO=y`), thread introspection queries,
high-resolution clock coverage, and native Zephyr bus-layer coverage.

- **`native_sim`** (Zephyr **v3.7.0 LTS**) and **`native_sim/native`**
  (Zephyr **v4.5.0**) — isolated checkouts of both release tags, built with
  the host GCC 13.3 toolchain and C++20, each passed **120/120** cases across
  **28** suites before the current additions. The adapter uses the public
  `k_work_queue_thread_get()` accessor to avoid v4.5 deprecated-member warnings.
- **`qemu_x86_64`** (Zephyr **v4.5.0**, two-CPU SMP) — CI stops QEMU on the
  final ztest verdict. A failure or a missing verdict fails the job.
  The local run used the GNU cross-compiler from SDK 0.17.4 with TLS enabled,
  not CI's SDK 1.0.1. It skipped delayed-work scheduling and passed the
  unsupported-timer reclamation test.
- **`nrf52840dk/nrf52840`** (**Renode**) — CI targets v3.7.0 LTS and v4.5.0.
  The image-size artifact uses `nrf52840dk_nrf52840` because GitHub Actions
  does not allow `/` in artifact names.

Changed adapter lines passed clang-tidy-18 with the GCC-only
`-fno-freestanding` and `-fno-reorder-functions` flags removed from a separate
analysis database. Whole-backend native clang-tidy remains unclean because of
those unsupported flags and existing findings outside the upgrade changes;
the original build database and production compiler flags were not altered.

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
| `osal_isr_context` | 1 | Timer-expiry ISR sets event flags and sends stream data |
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
| `osal_portable_features` | 8 | Event and stream contracts, owned loans, topic routing, checked cancellation lifecycle, event-driven readiness/cancellation, mutex policy/diagnostics, and multi-object waiting |

**Not covered** by the Zephyr suite: `result`/`error_code` smoke test,
timed-lock timeout paths for mutex and queue, and physical interrupt execution.

---

## FreeRTOS test suite (`tests/freertos/src/main.cpp`)

Built with CMake + FreeRTOS-Kernel v11 (GCC/POSIX simulation port).
Runs as a standard Linux process via CTest — no emulator required.
FreeRTOS-Kernel and doctest are fetched automatically by FetchContent. The
combined current suite registers 68 doctest cases across `main.cpp` and
`portable_features.cpp`; both static and dynamic allocation modes pass.

| Primitive | Cases | What is covered |
| --- | --- | --- |
| `osal::mutex` | 6 | construction, lock/unlock, try_lock, held-by-other-thread failure, timed-lock timeout, lock_guard |
| `osal::semaphore` | 4 | binary give/take, counting, take_for timeout, cross-thread signal |
| `osal::queue` | 3 | send/receive, FIFO order, full detection |
| `osal::mailbox` | 4 | construction, single-slot send/receive, alias/full detection, cross-thread handoff |
| `osal::timer` | 2 | one-shot fires once, periodic fires ≥4× |
| `osal::event_flags` | 5 | set+get, reserved masks, timer queue saturation/recovery, wait_any immediate, cross-thread set |
| `osal::stream_buffer` | 5 | construction and round-trip, pool exhaustion/recovery, full rejection, reset, `send_isr`/`receive_isr` |
| `osal::message_buffer` | 2 | send/receive, FIFO order |
| `osal::ring_buffer` | 1 | push/pop FIFO (header-only, backend-independent) |
| `osal::thread` | 5 | create+join, sleep_for elapsed, native task-notification round-trip, current/target stack-watermark queries, identity/priority introspection |
| `osal::condvar` | 1 | cross-thread wait+notify |
| `osal::barrier` | 1 | two-thread rendezvous through the shared emulated barrier |
| `osal::notification<Slots>` | 2 | portable notification round-trip and action semantics |
| `osal::object_wait_set` | 1 | queue readiness through the portable polling multiplexer |
| `osal::thread_local_data` | 1 | per-thread isolation |
| `osal::memory_pool` | 2 | alloc/free, exhaustion → nullptr |
| `result`/`error_code` | 1 | ok vs error, code() accessor |

**Notable gaps:** the POSIX simulator invokes ISR entry points from task context.
The event test suspends scheduling and fills the timer command queue to check
submission failure and recovery; this does not test physical interrupts.

**Backend fixes uncovered by this suite:**

- `freertos_backend.cpp`: `struct cb_pair` / `static pairs[]` were local to `osal_timer_create`;
  `osal_timer_destroy` could not cast the ID pointer. Fixed by hoisting `fr_cb_pair` and
  `fr_cb_pairs[]` to file scope (also fixed undefined `OSAL_FREERTOS_MAX_TIMERS` when
  `OSAL_FREERTOS_DYNAMIC_ALLOC` is defined).
- `freertos_backend.cpp`: `osal_thread_join` called `vTaskDelete` immediately without waiting
  for task completion. Fixed by introducing `fr_thread_ctx_t` (dynamic-alloc path) that wraps
  the user entry function and signals a binary semaphore on return; join waits on that semaphore.
- `freertos_backend.cpp`: `osal_message_buffer_available` returned `0` or `1` (boolean) instead
  of the actual next-message size. Fixed to use `xStreamBufferNextMessageLengthBytes`.

---

## NuttX test suite (`tests/nuttx/src/main.cpp`)

Built as a NuttX builtin application and run inside the NuttX `sim/nsh`
simulator (x86-64 Linux process).  The NuttX RTOS and its apps are cloned from
the latest `apache/nuttx` and `apache/nuttx-apps` main branches.

The suite source contains 30 test cases including four mailbox checks.  The
last recorded runtime rerun in this repo passed **30/30** on `sim/nsh`.

| Primitive | Cases | What is covered |
| --- | --- | --- |
| `osal::mutex` | 4 | lock/unlock, try_lock, lock_guard, timed-lock timeout |
| `osal::semaphore` | 4 | binary give/take, counting, take_for timeout, cross-thread signal |
| `osal::queue` | 2 | FIFO send/receive, full detection |
| `osal::mailbox` | 4 | construction, single-slot send/receive, alias/full detection, cross-thread handoff |
| `osal::timer` | 2 | one-shot fires once, periodic fires ≥4× |
| `osal::condvar` | 2 | cross-thread wait+notify, wait_for timeout |
| `osal::rwlock` | 2 | basic read/write lock, write_guard RAII |
| `osal::stream_buffer` | 2 | basic send/receive, reset |
| `osal::message_buffer` | 1 | FIFO send/receive |
| `osal::ring_buffer` | 1 | push/pop FIFO |
| `osal::thread` | 2 | create+join, sleep_for elapsed |
| `osal::thread_local_data` | 1 | per-thread isolation |
| `osal::memory_pool` | 2 | alloc/free, try_allocate → nullptr on exhaustion |
| `result`/`error_code` | 1 | ok vs error distinguishable |

---

## Code-path gaps (all backends)

These paths are difficult to reach on a hosted Linux target and are
**not covered** by any existing test:

| Gap | Reason |
| --- | --- |
| `nullptr` handle arguments | Error paths tested implicitly via destructors; no explicit null-handle test exists |
| `out_of_resources` on pool exhaustion (threads, mutexes) | Static pool sizes are large; needs a loop to exhaust |
| Full-queue / overflow behaviour under native RTOS or ISR paths | Hosted coverage exists for `queue`, `work_queue`, `stream_buffer`, and LCD bus drop-on-full semantics; native ISR-context exhaustion paths are still not systematic |
| ISR-safe variants (`give_isr`, `send_isr`, etc.) | Linux returns `not_supported`; cannot be exercised meaningfully on a hosted build |
| `WAIT_FOREVER` combined with thread cancellation | No cancellation support in OSAL |
| `NO_WAIT` (zero-timeout) fast-fail on every primitive | Not systematically tested |
| Timed-lock actually expiring (not just succeeding) | Covered for condvar, semaphore, rwlock, memory_pool; **missing** for mutex and queue |
| Memory ordering under relaxed CPU (`-march=native`) | Needs a dedicated TSan / TSAN-enabled build |

---

## Suggestions for new tests

The following would meaningfully increase confidence:

1. **`test_isr_paths.cpp`** — call `_isr` variants from task context to assert they return `ok`
   or `not_supported` as documented (semi-covered in stream_buffer already).
2. **`test_error_paths.cpp`** — systematically pass `nullptr` and already-destroyed handles to every public API.
3. **`test_no_wait.cpp`** — exercise `NO_WAIT` (zero-timeout) on mutex, semaphore, queue, rwlock when resource is unavailable.
4. **`test_stress.cpp`** — 4–8 threads hammering shared primitives for 30 seconds to surface
   memory-ordering and starvation bugs.
5. **FreeRTOS ISR-context tests** — a FreeRTOS-specific test that sets up a real timer ISR and
   calls `give_isr`/`send_isr` from interrupt context to verify the native FreeRTOS ISR API path.
6. **ThreadX / PX5 CI** — add compile+sim run once a permissively-licensed simulator (e.g. Eclipse ThreadX QEMU) is available.
7. **FreeRTOS v9 / v10** — add to the FreeRTOS CI matrix once backwards-compat validation is needed.

---

## How to add a test

1. Create `tests/test_<primitive>.cpp` following the pattern in existing files (doctest `TEST_CASE` / `SUBCASE`).
2. Add `osal_add_test(test_<primitive>  test_<primitive>.cpp)` to `tests/CMakeLists.txt`.
3. Rebuild: `cmake --build build -j$(nproc) && ctest --test-dir build --output-on-failure`.
4. Update this table.
