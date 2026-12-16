# MicrOSAL

**Micro Operating System Abstraction Layer** — a lightweight C++20
interface to common RTOS primitives, portable across seventeen embedded and
hosted operating systems.

- Requires a C++20 compiler; backend selection, capability checks, and fixed-storage constraints are validated at compile time with concepts and consteval helpers.
- Optional C++23 expected-returning adapters and C++26 bounded-container storage
    are selected by standard-library feature macros. C++20 remains the default;
    see the [optional feature contracts](docs/RELEASE_CONTRACT.md#optional-c-features).
- No virtual functions — all backend dispatch is resolved at compile time.
- No RTTI — compiles cleanly with `-fno-rtti`.
- Allocation-free on static-pool backends; POSIX-family backends use small heap-backed control objects.
- `noexcept` everywhere — errors returned via `osal::result`, never thrown.
- Single backend selected at compile time; zero dead code for the others.

Compile-time selection eliminates virtual dispatch, not the cost of validation,
backend calls, synchronization or diagnostics. See the [storage profiles](docs/threading_model.md)
and [0.3.0 migration notes](docs/RELEASE_CONTRACT.md#upgrading-to-030).

The `osal.hpp` umbrella intentionally omits the optional IRQ-mask guard.
Include `<osal/irq_mask_guard.hpp>` explicitly when using it; its default
implementation is out-of-line and does not pull RTOS SDK headers into public
headers.

```cpp
#include <osal/osal.hpp>      // or include individual headers

int main()
{
    osal::mutex mtx;
    osal::semaphore sem{osal::semaphore_type::binary, 0U};
    osal::queue<int, 8> q;
    const osal::timer_config timer_cfg{
        .callback = +[](void*) {},
        .period = osal::milliseconds{100},
    };
    osal::timer t{timer_cfg};
    osal::thread worker;
    if (!mtx.valid() || !sem.valid() || !q.valid() || !t.valid())
        return 1;

    {
        osal::mutex::lock_guard lg{mtx};
        // critical section
    }
    const osal::thread_config thread_cfg{
        .entry = +[](void* arg) { static_cast<osal::semaphore*>(arg)->give(); },
        .arg = &sem,
    };
    if (!worker.create(thread_cfg).ok())
        return 1;
    const bool signalled = sem.take_for(osal::milliseconds{100});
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
| `OSAL_BACKEND_FREERTOS` | FreeRTOS ≥ 10.0 |
| `OSAL_BACKEND_ZEPHYR` | Zephyr RTOS ≥ 3.0 |
| `OSAL_BACKEND_THREADX` | Azure RTOS ThreadX |
| `OSAL_BACKEND_PX5` | PX5 RTOS (ThreadX superset) |
| `OSAL_BACKEND_POSIX` | Any POSIX:2008 system |
| `OSAL_BACKEND_LINUX` | Linux ≥ 4.11 (epoll, timerfd, futex) |
| `OSAL_BACKEND_BAREMETAL` | No OS — cooperative, single-core |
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
| `mutex.hpp` | `osal::mutex` | Recursive or non-recursive mutex with timed lock |
| `semaphore.hpp` | `osal::semaphore` | Binary or counting semaphore; ISR-safe give |
| `queue.hpp` | `osal::queue<T, N>` | Fixed-capacity FIFO message queue; ISR-safe send/receive |
| `mailbox.hpp` | `osal::mailbox<T>` | Single-slot typed mailbox built on `queue<T, 1>` |
| `timer.hpp` | `osal::timer` | One-shot or periodic software timer |
| `thread.hpp` | `osal::thread` | RTOS task/thread with priority, affinity, stack config |
| `condvar.hpp` | `osal::condvar` | Condition variable (native or emulated) |
| `event_flags.hpp` | `osal::event_flags` | Matched-bit waits; use `osal::EVENT_BITS_MASK` for usable bits |
| `rwlock.hpp` | `osal::rwlock` | Reader/writer lock with RAII guards |
| `spinlock.hpp` | `osal::spinlock` | Native low-latency spinlock with compile-time support helpers |
| `irq_mask_guard.hpp` | `osal::irq_mask_guard` | Short local interrupt-masked critical section; explicit include |
| `barrier.hpp` | `osal::barrier` | Rendezvous barrier; native on pthread-family backends, shared emulation elsewhere |
| `stream_buffer.hpp` | `osal::stream_buffer` | SPSC byte ring; all-or-nothing writes and thresholded reads |
| `message_buffer.hpp` | `osal::message_buffer` | Framed messages; native on FreeRTOS |
| `memory_pool.hpp` | `osal::memory_pool` | Fixed-block memory pool (native or emulated) |
| `ring_buffer.hpp` | `osal::ring_buffer<T, N>` | Header-only SPSC ring buffer with bulk `try_push_n`/`try_pop_n`, backend-independent |
| `work_queue.hpp` | `osal::work_queue` | Task-context deferred work queue |
| `delayable_work.hpp` | `osal::delayable_work` | One-shot delayed work item built on `timer + work_queue` |
| `notification.hpp` | `osal::notification<Slots>` | Indexed 32-bit notification words with FreeRTOS-like update actions |
| `object_wait_set.hpp` | `osal::object_wait_set` | Portable polling wait-set for OSAL objects |
| `stop_token.hpp`, `wait_signal.hpp` | Stop tokens and explicit wake channels | Cooperative, event-driven cancellable waits |
| `diagnostics.hpp` | Resource and operation snapshots | Allocation-free counters, pool high-water marks, failures, contention and backlog |
| `bus/zero_copy_signal.hpp` | Owned-loan pub/sub | Bounded zero-copy fanout with immutable subscriber loans |
| `bus/topic_registry.hpp` | Typed registry | Allocation-free topic routing with checked unregister lifetimes |
| `thread_local_data.hpp` | `osal::thread_local_data` | Per-thread key/value storage |
| `wait_set.hpp` | `osal::wait_set` | Multi-object wait (Linux `epoll`, POSIX-family `poll`, PX5 native wait-set) |
| `clock.hpp` | Free functions | `osal_clock_monotonic_ms`, `_ticks`, `_tick_period_us` |
| `osal_c.h` | C API | Pure-C wrappers for core primitives plus notification and delayable_work; mailbox via `queue` capacity 1 |

### Optional add-on: Bus and Signals

The typed bus/pub-sub layer in `osal/bus/` is an optional header-only add-on,
not part of the core `osal.hpp` umbrella. Include its specific headers only
when an application needs channels, topics, registries, or premium pub/sub
features. Its independent hosted test gate is `bus-test`; this does not change
the core primitive API or introduce backend ABI hooks. The current decision is
to keep it in this repository as an optional add-on rather than split it into a
separate package.

Mailbox support is backend-universal: `osal::mailbox<T>` is a thin
`osal::queue<T, 1>` adapter, so any backend that implements queue semantics
supports mailbox automatically. ChibiOS already routes its queue backend
through native `mailbox_t` primitives internally.

The new higher-level RTOS-style helpers are portable too: `osal::notification`,
`osal::delayable_work`, and `osal::object_wait_set` are implemented on top of
existing OSAL primitives and do not require new per-backend ABI hooks.
`osal::wait_set` remains the native descriptor/object wait API where the host
OS provides one; `osal::object_wait_set` is the RTOS-object complement for
queue-like and event-like OSAL objects.

For event-driven object waits, pass a caller-owned `wait_signal` and optionally
a `stop_token`; producers must explicitly notify after updating observed state.
This preserves the original polling overload and does not claim automatic native
subscriptions. Genuine zero-copy pub/sub uses owned producer/subscriber loans,
not the legacy copying raw-pointer overload. Pools must outlive outstanding
loans. See the [release contract](docs/RELEASE_CONTRACT.md) and
[pub/sub ownership contract](docs/bus/premium_pubsub.md).

Checked wrappers retain `initialization_status()` and provide explicit lifecycle
results; use `mutex::checked_lock_guard` rather than assuming acquisition always
succeeds. Mutex configurations can request inheritance, ceiling and robustness
where implemented; unsupported policies return an error rather than silently
using defaults. The ABI-changing `0.1.0` release requires rebuilding consumers
and zero-initializing owning C handles before first creation.

Optional or native-only APIs also expose explicit support helpers. Use
`osal::spinlock::is_supported`, `osal::wait_set::is_supported`,
`osal::timer::is_supported`, `osal::delayable_work::is_supported`, and the
`osal::thread::supports_*` booleans for compile-time branching. When a code
path must refuse unsupported backends at build time, call
`require_support()` or the matching `thread::require_*_support()` helper.

The C bridge now covers `notification` and `delayable_work` as well.  Their C
handles are composite helper structs built from existing C OSAL primitives, so
they stay allocation-free without introducing new backend ABI requirements.

---

## Building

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
and its C++ consumers; the [feature table and examples](docs/RELEASE_CONTRACT.md#optional-c-features)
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

After installation, use `find_package(microsal CONFIG REQUIRED)` and link
`MicrOSAL::OSAL`, the same target name used by `add_subdirectory()`.
The legacy installed `MicrOSAL::microsal` target remains available.

```cmake
find_package(microsal 0.3.0 CONFIG REQUIRED)
target_link_libraries(myapp PRIVATE MicrOSAL::OSAL)
```

### Zephyr (west)

CI targets Zephyr **v3.7.0 LTS** and **v4.5.0** on `native_sim` and
`nrf52840dk/nrf52840` (Renode), with a two-CPU `qemu_x86_64` SMP profile on
v4.5.0. The v4.5.0 lane replaces v4.4.0 and uses
Zephyr SDK **1.0.1**, Python **3.12+**, and CMake **3.28+**; the LTS lane
retains SDK **0.16.8**. See the [integration guide](docs/backend_integration.md#zephyr-version-policy)
and [test instructions](docs/TestCoverage.md#running-the-zephyr-suite).

Place or symlink the repository into the Zephyr workspace modules directory:

```bash
ln -sfn /path/to/micrOSAL zephyrproject/modules/lib/microsal
```

Then build any application with the module enabled:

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

## Running the tests

### Linux / POSIX (doctest, CTest)

```bash
cmake -B build -DOSAL_BACKEND=LINUX -DOSAL_BUILD_TESTS=ON
cmake --build build -j$(nproc)
ctest --test-dir build --output-on-failure
```

Diagnostics default to `AUTO` (enabled when uint32 atomics are always
lock-free). Set `-DOSAL_DIAGNOSTICS=OFF` for builds that should omit diagnostic
counters, or `ON` to require lock-free diagnostics.

### Bare-metal

```bash
cmake -B build-baremetal -DOSAL_BACKEND=BAREMETAL -DOSAL_BUILD_TESTS=ON
cmake --build build-baremetal -j$(nproc)
ctest --test-dir build-baremetal --output-on-failure
```

The hosted doctest build enables a test-only synthetic tick/context helper so
the suite is self-driving under `ctest`. Production bare-metal integrations
still need the application to pump `osal_baremetal_tick()` or
`osal_baremetal_tick_with_timers()` from SysTick (or the platform equivalent).
Production thread creation returns `not_supported`; check
`osal::thread::is_supported`. The hosted separate-stack scheduler is not a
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

GNU and Clang builds now enable alignment-focused warnings on MicrOSAL targets:
`-Wcast-align`, `-Waddress-of-packed-member`, and on GCC also
`-Wcast-align=strict`.

For a hosted runtime pass that traps misaligned loads and stores under UBSan:

```bash
cmake -B build-align \
    -DOSAL_BACKEND=LINUX \
    -DOSAL_BUILD_TESTS=ON \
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

| Backend | Test suite | Runner | Status |
| --- | --- | --- | --- |
| Linux | CTest / doctest + scripts | Native process | ABI guards, version consistency, conformance, fault injection, and package tests |
| POSIX | CTest / doctest + scripts | Native process | Portable hosted regression and package tests |
| Bare-metal | CTest / doctest | Native process with hosted self-tick/context helper | ✅ 34/34 hosted regression binaries; production threads unsupported |
| RTEMS | CTest / doctest | Hosted POSIX profile, not the RTEMS SDK | ✅ 34/34 hosted binaries |
| INTEGRITY | CTest / doctest | Hosted POSIX profile, not the INTEGRITY SDK | ✅ 34/34 hosted binaries |
| FreeRTOS v11 | CTest / doctest | POSIX sim | Static and dynamic allocation modes, including timer queue saturation |
| ThreadX v6.4.2 | CTest / doctest | Real SDK Linux/GNU simulation port | ✅ 9 focused cases locally; pinned SDK CI job configured |
| NuttX (`sim/nsh`) | printf framework | NuttX sim on x86-64 Linux | ✅ 30/30 last recorded rerun |
| Zephyr (`native_sim`) | west build / Twister / ztest | Native process | v3.7.0 LTS and v4.5.0; CI targets both releases |
| Zephyr (`nrf52840dk`) | west build / Twister / ztest | Renode | ⚠️ CI targets v3.7.0 LTS and v4.5.0; the latest published Renode pass predates current suite additions |
| Zephyr M0+ (`nucleo_l073rz`) | west build | Compile/link only; no board or simulator run | CI checks that the backend and a minimal app build for ARMv6-M |
| PX5 / VxWorks / Micrium / ChibiOS / embOS / CMSIS-RTOS{,2} / QNX | External SDK or non-hosted integration | External SDK, BSP, simulator, or non-Ubuntu toolchain/environment required | Documented, not GitHub-hosted CI-built |

Several backends intentionally remain out of GitHub-hosted CI because their
source files depend on SDK/header sets, BSPs, simulators, or host toolchains
that are not provisioned on Ubuntu runners.
That includes PX5, VxWorks, Micrium, ChibiOS, embOS,
CMSIS-RTOS v1/v2, and QNX. Their integration points and feature expectations
are still documented, but validating them requires the corresponding external
integration environments. Some of those backends are open source upstream; the
gap here is CI availability, not licensing alone.

Host and simulator passes are not hardware/ISR/SMP certification. C++26 native
bounded-container validation is configured as an advisory, non-blocking CI job;
it requires a library with `std::inplace_vector` and does not replace the
required C++20/C++23 runs.

See [`docs/TestCoverage.md`](docs/TestCoverage.md) for the full primitive
coverage matrix and gap analysis.

### 1.0 readiness

Before declaring a 1.0 release, the project will publish an API/ABI stability
policy, distinguish documented backends from those validated against a real SDK
or simulator, and retain a human-review record for AI-assisted changes and
their validation evidence. These are release criteria, not claims that all
backends or changes already have that evidence; see the
[release contract](docs/RELEASE_CONTRACT.md#readiness-criteria-for-10).

---

## Documentation

| Document | Contents |
| --- | --- |
| [`docs/design.md`](docs/design.md) | Architecture, design principles, config/data split, capability matrix |
| [`docs/backend_integration.md`](docs/backend_integration.md) | How to port MicrOSAL to a new backend |
| [`docs/TestCoverage.md`](docs/TestCoverage.md) | Test suite inventory and coverage matrix |
| [`docs/threading_model.md`](docs/threading_model.md) | Thread lifecycle, priorities, and scheduling model |
| [`docs/c_api.md`](docs/c_api.md) | Pure-C API reference |
| [`docs/bus/bus_overview.md`](docs/bus/bus_overview.md) | Bus/signal layer overview, backend status, and usage notes |
| [`docs/diagrams/README.md`](docs/diagrams/README.md) | PlantUML diagram index and render instructions |

API documentation can be generated with Doxygen:

```bash
doxygen Doxyfile
# output → docs/doxygen/html/index.html
```

Generated Doxygen output is local-only, ignored by Git, and must not be committed.

---

## License

Apache License 2.0 — see [`LICENSE`](LICENSE).

> **AI generation disclosure:** a significant portion of this codebase was
> substantially generated with AI coding assistance (GitHub Copilot and similar
> tools). The human author directed the design, specification, review, curation,
> and testing of all AI-generated content. See [`NOTICE`](NOTICE) for the full
> disclosure and intellectual property notices.
