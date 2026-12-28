# embOS QEMU harness

Runs the embOS backend on QEMU `mps2-an385` (Cortex-M3) against SEGGER's
prebuilt embOS libraries. It checks the shared task-notification contract
(`../task_notify_contract.hpp`), ISR posts, application task-event isolation,
thread join and timed join, and blocking versus polling semaphore and mutex
waits.
Native event checks cover manual reset, separately arriving bits, polling,
finite and forever waits, selective clearing, competing clears after polling
and blocking matches, and rejection of disjoint partial snapshots. A separate
waiter clears the posted bits before the blocked task resumes, including
when a task or ISR completes a mask that was already partly set. Link-time
native-call wrappers also simulate long waits and tick rollover, verifying
full-duration semaphore, mutex, join, event and
notification timeouts and a 30-day sleep without waiting in real time.

It is not part of CI. embOS is licensed by SEGGER: the CMSIS-embOS pack is
covered by the SEGGER Friendly License, which allows non-commercial use and
evaluation only. Read `License.txt` in the pack before enabling the download.

## Requirements

- Arm GNU toolchain (`arm-none-eabi-gcc`/`g++` with newlib-nano)
- `qemu-system-arm` with the `mps2-an385` machine
- CMake 3.20 or later

## Build and run

Download the pack (embOS 5.18.0 in CMSIS-embOS 1.1.1, SHA-256 checked):

```sh
cmake -S tests/embos -B build-embos -DOSAL_EMBOS_ACCEPT_SEGGER_SFL=ON
cmake --build build-embos
ctest --test-dir build-embos --output-on-failure
```

Or use an embOS tree you already have, containing `Include/GCC/RTOS.h` and
`Library/GCC/libosT7L<mode>.a`:

```sh
cmake -S tests/embos -B build-embos -DOSAL_EMBOS_DIR=/path/to/embOS
```

`OSAL_EMBOS_LIBMODE` selects the library and the matching `OS_LIBMODE_*`
define (default `DP`; also `XR`, `R`, `S`, `SP`, `D`, `DT`).

The test prints `FAIL: <check>` for each failed check, `FATAL: OS_Error <code>`
if embOS reports an error, and a final `embOS harness: N/M checks passed`
line. QEMU exits with status 0 only when every check passes.
