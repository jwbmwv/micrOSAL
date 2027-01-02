# MicrOSAL 1.0.0 Backend Support Matrix

Tiers set maintenance priorities, not hardware qualification. The reference
profiles for [shared conformance](TestCoverage.md) are
Linux, POSIX, FreeRTOS and Zephyr. See the [release criteria](RELEASE_CONTRACT.md)
for the evidence required before publication.

## Support tiers

- **Tier 1:** primary release focus. Reference configurations run the
  shared portable-core checks and backend-specific regression suites.
- **Tier 2:** maintained integration. Reproducible reference environments run
  backend tests, but coverage and target qualification are narrower.
- **Integration:** source and integration contracts are provided; no complete
  release-level validation commitment is made.

A tier does not imply that every optional capability is available. The
[capability matrix](capability_matrix.md) defines compile-time feature support.
Evidence labels describe what was actually built or run; hosted profiles and
simulators are not physical hardware qualification.

| Backend/profile | Tier | Current evidence | Qualification boundary |
| --- | --- | --- | --- |
| FreeRTOS V11.1.0 | 1 — embedded | POSIX simulator tests in static and dynamic allocation modes and with 32-bit ticks across a tick wrap; Cortex-M4F cross-build | No physical-board runtime or ISR timing evidence |
| Zephyr v3.7.0 LTS / v4.5.0 | 1 — embedded | `native_sim` and nRF52840 Renode CI profiles; v4.5.0 also has two-CPU QEMU SMP and Cortex-M0+ compile/link checks | No physical-board qualification |
| Linux | 1 — native development | Native CMake/CTest suite and package-consumer checks | Does not establish embedded real-time behavior |
| POSIX | 2 — portable development | Native CMake/CTest suite | Evidence is for the tested host and configuration |
| ThreadX v6.4.2 | 2 — maintained integration | Pinned SDK and Linux/GNU simulation-port tests, including the monotonic clock across a `tx_time_get()` wrap | No board, ISR, or SMP qualification |
| NuttX (`sim/nsh`) | 2 — maintained integration | Simulator test application tracking upstream `main` | Record kernel and apps revisions; no deployed-board evidence |
| Bare-metal; RTEMS; INTEGRITY | Integration | Hosted helper or POSIX-profile regression tests | Not target SDK or physical-device validation |
| PX5; VxWorks; Micrium; ChibiOS; QNX; CMSIS-RTOS v1/v2 | Integration | Documented integration contracts | SDK/BSP-specific validation is not part of the current hosted release gate |
| embOS 5.18.0 | Integration | Local QEMU `mps2-an385` harness (`tests/embos/`) against SEGGER's prebuilt libraries; not in CI | No board or ISR-latency measurements |

Physical Cortex-M qualification is pending for both embedded Tier 1 profiles.

One-off `-Wall -Wextra` compile checks against vendor headers (not part of CI;
nothing was linked or run) pass for:

- CMSIS-RTOS2 and CMSIS-RTOS v1 against the ARM CMSIS_5 headers, for the host
  and Cortex-M33.
- Micrium against uC/OS-III, uC-CPU and uC-LIB (weston-embedded) with the
  ARMv6-M and ARMv7-M ports. `uc_irq_guard` uses `CPU_CRITICAL_ENTER()`/`EXIT()`,
  so it matches either `CPU_SR_Save()` signature. The ARMv7-M port requires the
  application's `cpu_cfg.h` to define `CPU_CFG_NVIC_PRIO_BITS` (4 on STM32);
  the uC-CPU template leaves it disabled.
- ChibiOS against RT 7.0.6 (`stable_21.11.x`) and RT 8.0.0 (trunk), with 32-
  and 16-bit `systime_t`. The working-area pointer is cast to whichever type
  `chThdCreateStatic()` declares (`void*` in RT 7, `stkline_t*` in RT 8).
- embOS against the GCC `RTOS.h` of embOS 5.18.0 (SEGGER's `CMSIS-embOS` 1.1.1
  pack), in `OS_LIBMODE_DP` and `OS_LIBMODE_R`. The backend now uses only APIs
  in that header and SEGGER's UM01001 manual. Event objects use
  `OS_EVENT_RESET_MODE_MANUAL` so reads do not consume bits, and
  `osal_thread_sleep_ms()` converts with `OS_TIME_Convertms2Ticks()`.

The embOS QEMU harness (`tests/embos/`, see its README) links the backend
against the pack's Cortex-M3 libraries and runs on QEMU `mps2-an385`: 79/79
checks pass with each of the seven libraries (`XR`, `R`, `S`, `SP`, `D`, `DP`,
`DT`). It covers the shared task-notification contract, ISR posts, application
task-event isolation, thread join (including timed join and slot reuse), and
blocking versus polling semaphore and mutex waits. It found two defects that
compile checks missed, both now fixed:

- Thread entries that returned hit `OS_Error(155)`
  (`OS_ERR_TASK_ENDS_WITHOUT_TERMINATE`), and join returned before the entry
  function finished. Entries now return into a trampoline that signals join and
  parks; join waits (with a timeout, so `has_timed_join` is now true) and then
  terminates the parked task.
- `OS_SEMAPHORE_Take()` and `OS_MUTEX_Lock()` never block, but were used for
  forever waits, so `take()` and `lock()` returned without the resource (embOS
  then raised `OS_ERR_MUTEX_OWNER` on unlock). Forever waits now use the
  `*Blocked` calls, and zero-timeout polls use the non-blocking calls instead
  of a one-tick timed wait.

Task notifications used to OR the value into the task's event bits, so a value
of 0 never woke the waiter. They now overwrite a per-thread word, marked
pending by the reserved `OSAL_EMBOS_NOTIFY_EVENT` task-event bit (default: the
top `OS_TASKEVENT` bit), matching FreeRTOS.

The embOS QEMU harness exercises event flags with timed and indefinite
waits, including competing clears after task and ISR posts.

PX5, VxWorks and QNX were not compiled.
