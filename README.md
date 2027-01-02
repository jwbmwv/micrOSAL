# MicrOSAL

**Micro Operating System Abstraction Layer** — a lightweight C++20
interface to common RTOS primitives with seventeen selectable backends.
See the [1.0.0 support matrix](docs/backend_support.md) for tested configurations
and the [release contract](docs/RELEASE_CONTRACT.md) for stability guarantees.

- Concepts and `consteval` helpers check the selected backend, capabilities
  and storage constraints at compile time.
- Optional C++23 expected-returning adapters and C++26 bounded-container storage
  are selected by standard-library feature macros. C++20 remains the default.
- No virtual functions — all backend dispatch is resolved at compile time.
- No RTTI — compiles cleanly with `-fno-rtti`.
- Allocation-free on static-pool backends; POSIX-family backends use small heap-backed control objects.
- Errors are reported through `microsal::result` or C status codes, not exceptions.
- Only the selected backend is linked.

Compile-time selection eliminates virtual dispatch, not the cost of validation,
backend calls, synchronization or diagnostics. See the [storage profiles](docs/threading_model.md).

Include `<microsal/microsal.hpp>` for C++ or `<microsal/osal_c.h>` for C11.

The `microsal.hpp` umbrella intentionally omits the optional IRQ-mask guard.
Include `<microsal/irq_mask_guard.hpp>` explicitly when using it; its default
implementation is out-of-line and does not pull RTOS SDK headers into public
headers.

```cpp
#include <microsal/microsal.hpp>      // or include individual headers

int main()
{
    microsal::mutex mtx;
    microsal::semaphore sem{microsal::semaphore_type::binary, 0U};
    microsal::queue<int, 8> q;
    const microsal::timer_config timer_cfg{
        .callback = +[](void*) {},
        .period = microsal::milliseconds{100},
    };
    microsal::timer t{timer_cfg};
    microsal::thread worker;
    if (!mtx.valid() || !sem.valid() || !q.valid() || !t.valid())
        return 1;

    {
        microsal::mutex::checked_lock_guard lg{mtx};
        if (!lg.owns_lock())
            return 1;
        // critical section
    }
    const microsal::thread_config thread_cfg{
        .entry = +[](void* arg) { (void)static_cast<microsal::semaphore*>(arg)->checked_give(); },
        .arg = &sem,
    };
    if (!worker.create(thread_cfg).ok())
        return 1;
    const bool signalled = sem.take_for(microsal::milliseconds{100});
    const auto joined = worker.join();
    return signalled && joined.ok() ? 0 : 1;
}
```

This hosted example uses backend-managed thread stacks. Embedded applications
must supply the stack storage and supported lifecycle required by their backend.

---

## Backends

| Backend constant | RTOS / OS |
| --- | --- |
| `OSAL_BACKEND_FREERTOS` | FreeRTOS |
| `OSAL_BACKEND_ZEPHYR` | Zephyr RTOS |
| `OSAL_BACKEND_THREADX` | Eclipse ThreadX |
| `OSAL_BACKEND_PX5` | PX5 RTOS (ThreadX superset) |
| `OSAL_BACKEND_POSIX` | POSIX threads and synchronization |
| `OSAL_BACKEND_LINUX` | Linux ≥ 4.11 (epoll, timerfd, futex) |
| `OSAL_BACKEND_BAREMETAL` | No OS — single context, no production threads |
| `OSAL_BACKEND_VXWORKS` | VxWorks 7 |
| `OSAL_BACKEND_NUTTX` | Apache NuttX ≥ 12 |
| `OSAL_BACKEND_MICRIUM` | Micrium µC/OS-III |
| `OSAL_BACKEND_CHIBIOS` | ChibiOS/RT ≥ 21 |
| `OSAL_BACKEND_EMBOS` | SEGGER embOS |
| `OSAL_BACKEND_QNX` | QNX Neutrino RTOS |
| `OSAL_BACKEND_RTEMS` | RTEMS (POSIX profile) |
| `OSAL_BACKEND_INTEGRITY` | Green Hills INTEGRITY (pthread profile) |
| `OSAL_BACKEND_CMSIS_RTOS` | ARM CMSIS-RTOS v1 |
| `OSAL_BACKEND_CMSIS_RTOS2` | ARM CMSIS-RTOS2 |

---

## Primitives

| Header | Primitive | Description |
| --- | --- | --- |
| `mutex.hpp` | `microsal::mutex` | Recursive or non-recursive mutex with timed lock |
| `semaphore.hpp` | `microsal::semaphore` | Binary or counting semaphore; ISR-safe give |
| `queue.hpp` | `microsal::queue<T, N>` | Fixed-capacity FIFO message queue; ISR-safe send/receive |
| `mailbox.hpp` | `microsal::mailbox<T>` | Single-slot typed mailbox built on `queue<T, 1>` |
| `timer.hpp` | `microsal::timer` | One-shot or periodic software timer |
| `thread.hpp` | `microsal::thread` | RTOS task/thread with priority, affinity, stack config |
| `condvar.hpp` | `microsal::condvar` | Condition variable (native or emulated) |
| `event_flags.hpp` | `microsal::event_flags` | Matched-bit waits; use `microsal::EVENT_BITS_MASK` for usable bits |
| `rwlock.hpp` | `microsal::rwlock` | Reader/writer lock with RAII guards |
| `spinlock.hpp` | `microsal::spinlock` | Native low-latency spinlock with compile-time support helpers |
| `irq_mask_guard.hpp` | `microsal::irq_mask_guard` | Short local interrupt-masked critical section; explicit include |
| `barrier.hpp` | `microsal::barrier` | Rendezvous barrier; native on pthread-family backends, shared emulation elsewhere |
| `stream_buffer.hpp` | `microsal::stream_buffer` | SPSC byte ring; all-or-nothing writes and thresholded reads |
| `message_buffer.hpp` | `microsal::message_buffer` | Framed messages; native on FreeRTOS |
| `memory_pool.hpp` | `microsal::memory_pool` | Fixed-block memory pool (native or emulated) |
| `ring_buffer.hpp` | `microsal::ring_buffer<T, N>` | Header-only SPSC ring buffer with bulk `try_push_n`/`try_pop_n`, backend-independent |
| `work_queue.hpp` | `microsal::work_queue` | Task-context deferred work queue |
| `delayable_work.hpp` | `microsal::delayable_work` | One-shot delayed work item built on `timer + work_queue` |
| `notification.hpp` | `microsal::notification<Slots>` | Indexed 32-bit notification words with FreeRTOS-like update actions |
| `object_wait_set.hpp` | `microsal::object_wait_set` | Polling or explicitly signalled waits for OSAL objects |
| `stop_token.hpp`, `wait_signal.hpp` | Stop tokens and explicit wake channels | Cooperative, event-driven cancellable waits |
| `diagnostics.hpp` | Resource and operation snapshots | Allocation-free counters, pool high-water marks, failures, contention and backlog |
| `bus/zero_copy_signal.hpp` | Owned-loan pub/sub | Bounded zero-copy fanout with immutable subscriber loans |
| `bus/topic_registry.hpp` | Typed registry | Allocation-free topic routing with checked unregister lifetimes |
| `thread_local_data.hpp` | `microsal::thread_local_data` | Per-thread key/value storage |
| `wait_set.hpp` | `microsal::wait_set` | Multi-object wait (Linux `epoll`, POSIX-family `poll`, PX5 native wait-set) |
| `clock.hpp` | Free functions | `osal_clock_monotonic_ms`, `_ticks`, `_tick_period_us` |
| `osal_c.h` | C API | Pure-C wrappers for core primitives plus notification and delayable_work; mailbox via `queue` capacity 1 |

### Optional add-on: Bus and Signals

The typed bus/pub-sub layer in `osal/bus/` is an optional header-only add-on,
not part of the core `microsal.hpp` umbrella. Include its specific headers only
when an application needs channels, topics, registries, or premium pub/sub
features. Its independent hosted test gate is `bus-test`; this does not change
the core primitive API or introduce backend ABI hooks. For zero-copy pub/sub,
use owned producer/subscriber loans; the raw-pointer overload copies data.
Pools must outlive outstanding loans. See the
[pub/sub ownership contract](docs/bus/premium_pubsub.md).

### Using the portable core

Use `microsal::wait_set` for native descriptors where supported. For OSAL objects,
use `microsal::object_wait_set` with polling or a caller-owned `wait_signal` and
optional `stop_token`. Producers must notify the signal after updating state.

Checked wrappers retain `initialization_status()` and provide explicit lifecycle
results; use `mutex::checked_lock_guard` rather than assuming acquisition always
succeeds. Mutex configurations can request inheritance, ceiling and robustness
where implemented; unsupported policies return an error rather than silently
using defaults. In C, zero-initialize owning handles before first creation
and never copy a live handle. See the [C interface](docs/c_api.md).

Optional or native-only APIs also expose explicit support helpers. Use
`microsal::spinlock::is_supported`, `microsal::wait_set::is_supported`,
`microsal::timer::is_supported`, `microsal::delayable_work::is_supported`, and the
`microsal::thread::supports_*` booleans for compile-time branching. When a code
path must refuse unsupported backends at build time, call
`require_support()` or the matching `thread::require_*_support()` helper.

Use ISR entry points only when the corresponding capability is advertised.
Timer support alone does not imply that a started timer can be reclaimed or
that delayed work is supported.

---

## Building

micrOSAL requires the microUtil `micro::core` target. Add microUtil before
micrOSAL in a parent CMake project, or install microUtil and set
`CMAKE_PREFIX_PATH` to its installation prefix. Installed micrOSAL packages
also require microUtil.

### Shared hosted workflow

With CMake 3.25+ and Ninja, use the same contributor commands as microLA and
microHAL:

```bash
cmake --preset host-debug
cmake --build --preset host-debug --parallel 2
ctest --preset host-debug
```

Use `host-release` for an optimized build. These presets enable hosted Linux
tests and examples in `build/<preset>`; existing backend-specific and manual
flows remain available. See [CONTRIBUTING.md](CONTRIBUTING.md) for formatting,
static analysis, and the [documentation index](docs/README.md) for all guides.

### Standalone CMake (Linux, POSIX, FreeRTOS, …)

```bash
cmake -B build \
      -DOSAL_BACKEND=LINUX \
      -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
```

To opt into a newer standard, use a separate build directory:

```bash
cmake -B build-cxx23 -DOSAL_BACKEND=LINUX -DCMAKE_CXX_STANDARD=23
cmake --build build-cxx23 --parallel
```

`CMAKE_CXX_STANDARD=26` is also preserved when supported by CMake and the
compiler. A newer language mode alone does not provide missing standard-library
features. Use a consistent language mode and library configuration for MicrOSAL
and its C++ consumers; the [feature table and examples](docs/RELEASE_CONTRACT.md)
describe availability and error handling.

Supported `-DOSAL_BACKEND` values: `FREERTOS ZEPHYR THREADX PX5 POSIX LINUX
BAREMETAL VXWORKS NUTTX MICRIUM CHIBIOS EMBOS QNX RTEMS INTEGRITY
CMSIS_RTOS CMSIS_RTOS2`

For RTOS backends that require external headers:

```bash
cmake -B build \
      -DOSAL_BACKEND=FREERTOS \
      -DOSAL_FREERTOS_TICK_BITS=32 \
      -DOSAL_RTOS_INCLUDE_DIR="/path/to/config;/path/to/FreeRTOS-Kernel/include;/path/to/FreeRTOS-Kernel/portable/GCC/ARM_CM4F"
cmake --build build -j$(nproc)
```

Choose the port and tick width for your target. All FreeRTOS translation units,
including installed-package consumers, need the same `FreeRTOSConfig.h` on
their include path. SDK paths are not embedded in the installed package.

Install with `cmake --install build --prefix /path/to/prefix`. Set
`CMAKE_PREFIX_PATH` to that prefix when configuring the consumer. Link
`microsal::microsal`, the same target used with `add_subdirectory()`:

```cmake
find_package(microsal 1.0.0 CONFIG REQUIRED)
target_link_libraries(myapp PRIVATE microsal::microsal)
```

### Zephyr (west)

CI targets Zephyr **v3.7.0 LTS** and **v4.5.1** on `native_sim` and
`nrf52840dk/nrf52840` (Renode), with a two-CPU `qemu_x86_64` SMP profile on
v4.5.1. The v4.5.1 lane uses
Zephyr SDK **1.0.1**, Python **3.12+**, and CMake **3.28+**; the LTS lane
uses SDK **0.16.8**. See the [integration guide](docs/backend_integration.md)
and [test instructions](docs/TestCoverage.md).

Enable `CONFIG_MICRO_OSAL=y` in the application and point west at the module:

```bash
west build -b native_sim path/to/app \
    -- -DEXTRA_ZEPHYR_MODULES=/path/to/micrOSAL
```

Kconfig options are exposed under `CONFIG_MICRO_OSAL*`.

### Apache NuttX

Symlink (or clone) the test app into the NuttX apps tree and enable it via
`CONFIG_TESTING_MICROSAL_TEST=y`. For the C++20 test app, the NuttX build
config must also enable the toolchain C++ runtime via `CONFIG_HAVE_CXX=y`,
`CONFIG_LIBCXXTOOLCHAIN=y`, `CONFIG_LIBSUPCXX_TOOLCHAIN=y`, and
`CONFIG_CXX_STANDARD="gnu++20"`. See [`docs/TestCoverage.md`](docs/TestCoverage.md)
for the full build recipe.

---

## Core Examples

The Linux-hosted core examples demonstrate queue producer/consumer handoff,
deadline-based periodic work, and cooperative shutdown:

```bash
cmake -B build-examples -DOSAL_BACKEND=LINUX -DMICROSAL_BUILD_EXAMPLES=ON
cmake --build build-examples --parallel
./build-examples/examples/core/example_producer_consumer
./build-examples/examples/core/example_periodic_worker
./build-examples/examples/core/example_graceful_shutdown
```

These examples use host-managed thread stacks. Embedded applications must
provide stack storage and satisfy the selected backend's thread requirements.

---

## Stress Tests and Benchmarks

The bounded Linux stress test transfers 200,000 ordered queue items and repeats
10,000 mutex/semaphore lifecycles:

```bash
cmake -B build-stress -DOSAL_BACKEND=LINUX -DMICROSAL_BUILD_TESTS=ON \
    -DMICROSAL_BUILD_STRESS_TESTS=ON
cmake --build build-stress --target test_resource_stress --parallel
ctest --test-dir build-stress --output-on-failure -L stress
```

Opt-in microbenchmarks compare uncontended OSAL operations with standard
library counterparts:

```bash
cmake -B build-bench -DOSAL_BACKEND=LINUX -DMICROSAL_BUILD_BENCHMARKS=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-bench --target microsal_benchmarks microsal_contention microsal_lifecycle --parallel
./build-bench/benchmarks/microsal_benchmarks
./build-bench/benchmarks/microsal_contention
./build-bench/benchmarks/microsal_lifecycle
```

The contention benchmark reports throughput and p50, p95 and p99 latency.
One, two, four and eight workers time 100,000 mutex acquisitions each. A producer and consumer
then transfer 100,000 sequenced messages at each of two queue depths.
Latency runs from before send to after receipt, including producer blocking
and time in the queue. Each transfer has a two-second wait limit.
The benchmark checks the final shared counter, message order and queue drain.

See the [performance report](docs/performance.md) for measurements and regression checks.
Record CPU, kernel, compiler, build type, diagnostics mode, and tick width
alongside results. These hosted measurements are comparative samples, not
embedded timing guarantees or target qualification.

---

## Running the tests

### Linux / POSIX (doctest, CTest)

```bash
cmake -B build -DOSAL_BACKEND=LINUX -DMICROSAL_BUILD_TESTS=ON
cmake --build build -j$(nproc)
ctest --test-dir build --output-on-failure
```

Diagnostics default to `OFF` to avoid instrumentation overhead. Set
`-DOSAL_DIAGNOSTICS=ON` to require lock-free diagnostic counters, or `AUTO` to
enable them only when uint32 atomics are always lock-free.

### Bare-metal

```bash
cmake -B build-baremetal -DOSAL_BACKEND=BAREMETAL -DMICROSAL_BUILD_TESTS=ON
cmake --build build-baremetal -j$(nproc)
ctest --test-dir build-baremetal --output-on-failure
```

The hosted doctest build enables a test-only synthetic tick/context helper so
the suite is self-driving under `ctest`. Production bare-metal integrations
still need the application to pump `osal_baremetal_tick()` or
`osal_baremetal_tick_with_timers()` from SysTick (or the platform equivalent).
Production thread creation returns `not_supported`; check
`microsal::thread::is_supported`. The hosted separate-stack scheduler is not a
production target context-switch port.

### FreeRTOS v11 (POSIX simulation, no emulator)

```bash
cmake -B build-freertos tests/freertos -DCMAKE_BUILD_TYPE=Debug
cmake --build build-freertos -j$(nproc)
ctest --test-dir build-freertos --output-on-failure
```

FreeRTOS-Kernel v11 and doctest are fetched automatically via CMake
`FetchContent`.

### Zephyr (Twister)

```bash
source /path/to/zephyr-env.sh
"$ZEPHYR_BASE/scripts/twister" -T /path/to/micrOSAL/tests/zephyr -p native_sim \
    --extra-args="EXTRA_ZEPHYR_MODULES=/path/to/micrOSAL"
```

### NuttX sim/nsh

```bash
# With the symlink already in place (see Building → Apache NuttX):
printf 'microsal_test\nexit\n' | timeout 120 ./nuttx/build/nuttx
```

### Alignment diagnostics

GNU and Clang builds enable alignment-focused warnings on MicrOSAL targets:
`-Wcast-align`, `-Waddress-of-packed-member`, and on GCC also
`-Wcast-align=strict`.

For a hosted runtime pass that traps misaligned loads and stores under UBSan:

```bash
cmake -B build-align \
    -DOSAL_BACKEND=LINUX \
    -DMICROSAL_BUILD_TESTS=ON \
    -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_C_FLAGS="-fsanitize=address,undefined,alignment -fno-omit-frame-pointer" \
    -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined,alignment -fno-omit-frame-pointer" \
    -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined,alignment"
cmake --build build-align -j$(nproc)
ctest --test-dir build-align --output-on-failure
```

To keep unaligned access out of target builds, prefer `alignas(T)` storage,
copy untrusted byte buffers into typed objects with `std::memcpy` instead of
casting raw pointers, and on strict-alignment targets such as Cortex-M consider
toolchain flags such as `-mno-unaligned-access` or `-mstrict-align` when your
toolchain and core support them.

---

## Test coverage

Linux, POSIX, FreeRTOS and Zephyr run the same [portable conformance
checks](docs/TestCoverage.md). Host and simulator results
are not physical-board qualification. See the [backend support matrix](docs/backend_support.md)
for the scope of each profile and the [release criteria](docs/RELEASE_CONTRACT.md)
for evidence required before publication.

---

## Documentation

| Document | Contents |
| --- | --- |
| [`docs/design.md`](docs/design.md) | Architecture, design principles, config/data split, capability matrix |
| [`docs/backend_integration.md`](docs/backend_integration.md) | How to port MicrOSAL to a new backend |
| [`docs/RELEASE_CONTRACT.md`](docs/RELEASE_CONTRACT.md) | Public API/ABI policy and release criteria |
| [`docs/backend_support.md`](docs/backend_support.md) | Backend support tiers and validation evidence |
| [Timeout audit](docs/timeout_audit.md) | Backend wait budgets, polling and error differences |
| [RAM measurements](docs/memory_measurements.md) | Hosted and Cortex-M4 wrapper, allocation and pool sizes |
| [`docs/lifecycle_validation.md`](docs/lifecycle_validation.md) | Lifecycle guarantees, validation evidence and performance measurements |
| [`docs/capability_matrix.md`](docs/capability_matrix.md) | Compile-time capabilities by backend |
| [`docs/configuration.md`](docs/configuration.md) | Build options and resource limits |
| [`docs/TestCoverage.md`](docs/TestCoverage.md) | Test suite inventory and coverage matrix |
| [`docs/threading_model.md`](docs/threading_model.md) | Thread lifecycle, priorities, and scheduling model |
| [`docs/c_api.md`](docs/c_api.md) | Pure-C API reference |
| [`docs/bus/bus_overview.md`](docs/bus/bus_overview.md) | Bus/signal layer overview, backend status, and usage notes |
| [`docs/diagrams/README.md`](docs/diagrams/README.md) | PlantUML diagram index and render instructions |

API documentation can be generated with Doxygen:

```bash
bash scripts/generate_docs.sh
# output → docs/doxygen/html/index.html
```

Generated Doxygen output is local-only, ignored by Git, and must not be committed.

---

## License

First-party code is licensed exclusively under the [Apache License 2.0](LICENSE).
See [NOTICE](NOTICE) for attribution and [AI_DISCLOSURE.md](AI_DISCLOSURE.md)
for information about AI-assisted development.
