# Timeout and error semantics audit

This source review covers task-context queue send/receive, semaphore take,
mutex acquisition and interrupted pthread sleeps across the 17 selectable
backends. The table describes an initialized queue on an ordinary full
send or empty receive. It records the backend result before conversion
to a boolean. See the [release contract](RELEASE_CONTRACT.md) for the
portable guarantees and [capabilities](capability_matrix.md) for availability.
ISR entry points, timer teardown, joins and composite waits require separate
contracts.

| Backend | Unsuccessful poll | Finite expiry | Implementation and caveats |
| --- | --- | --- | --- |
| Linux | would_block | timeout | Monotonic mutex and condition deadline shared by send and receive paths |
| POSIX | would_block | timeout | Realtime mutex deadline and configured condition clock |
| RTEMS | would_block | timeout | Includes POSIX implementation |
| INTEGRITY | would_block | timeout | Includes POSIX implementation |
| NuttX | would_block | timeout | Condition wait followed by nonblocking native message queue access, with a peek cache |
| FreeRTOS | would_block | timeout | wait_result maps failed native waits by original OSAL token |
| Zephyr | would_block | timeout | Maps -ENOMSG and -EAGAIN separately, other queue errors to unknown |
| Bare-metal | would_block | timeout | Cooperative retries use a single tick deadline |
| ThreadX | would_block | timeout | TX_QUEUE_FULL and TX_QUEUE_EMPTY use the requested wait mode. Other native failures return unknown |
| PX5 | would_block | timeout | Same queue status mapping as ThreadX |
| VxWorks | would_block | timeout | Distinguishes object unavailable from timeout via errnoGet |
| ChibiOS | would_block | timeout | Only MSG_TIMEOUT is classified as an unsatisfied wait. Reset returns unknown |
| CMSIS-RTOS v1 | would_block | timeout | Send retries use elapsed system ticks converted to milliseconds |
| CMSIS-RTOS2 | would_block | timeout | osErrorResource and osErrorTimeout map separately. Other failures return unknown |
| embOS | would_block | timeout | Tick polling with chunked timeout tracking |
| Micrium | would_block | timeout | Tick polling with elapsed tick subtraction |
| QNX | would_block | timeout | Nonblocking descriptor for polls and monotonic deadlines for timed calls. Errors other than expected EAGAIN or ETIMEDOUT return unknown |

## Wait budget and error handling

- The shared [pthread queue helper](../src/common/pthread_queue_wait.hpp)
  tries the mutex once for a poll. A busy mutex can produce would_block
  even when data or capacity exists. A finite wait tries the mutex first.
  If the transfer is ready it skips deadline conversion. Otherwise it sets
  the condition deadline before any blocking mutex or condition wait and
  reuses that deadline on every wakeup.
  Infinite waits use blocking calls. Unexpected pthread wait failures
  return unknown. A condition wait must reacquire its mutex before returning,
  so scheduler delays and reacquisition can still delay the caller.
- Linux uses CLOCK_MONOTONIC for queue mutex and condition waits.
  POSIX and NuttX compute the mutex deadline separately using CLOCK_REALTIME
  for pthread_mutex_timedlock. Clock adjustments can affect that phase.
  The condition deadline remains fixed. Linux semaphore waits use CLOCK_MONOTONIC.
  POSIX uses CLOCK_REALTIME. Both retry interrupted blocking waits without
  extending the deadline. For a semaphore poll on Linux, POSIX and QNX,
  only EAGAIN maps to `would_block`. EINVAL maps to `invalid_argument` and
  other polling errors map to `unknown`. Linux and POSIX also preserve
  EINVAL on finite and indefinite takes.
- Linux, POSIX, NuttX and QNX resume nanosleep with the returned remainder
  after EINTR. Signal-handler time and scheduling may extend wall time.
  RTEMS and INTEGRITY inherit the POSIX behavior.
- FreeRTOS mutex failures use the original token. Zephyr distinguishes
  -EBUSY from -EAGAIN. ThreadX and PX5 classify TX_NOT_AVAILABLE and
  TX_NO_INSTANCE by wait mode. ChibiOS finite mutex acquisition retries
  once per tick. Its native mutex API has no portable timed acquisition.
- Emulated reader/writer locks, event waits, work queue flushes, pool
  allocations and condition waits include initial guard acquisition in
  the budget. Pool allocation returns the permit if the guard is busy.
  Condition waits still reacquire the caller mutex and release waiter
  slots before returning. Event waits also must reclaim their waiter slot.
  Cleanup can outlast the deadline. Emulated stream and message buffer
  loops already subtract elapsed ticks before retrying.
- A finite pthread work queue flush first tries the mutex. A completed
  snapshot needs no clock read. Otherwise the condition deadline is set
  before blocking. Only a busy mutex needs a separate realtime deadline.
  Pthread and shared emulated queues snapshot the submitted count without
  adding a marker. A zero wait returns timeout if captured work is still
  outstanding, or would_block if the queue mutex is busy. Cancelling queued
  work retires it after any running callback returns. Later submissions do
  not extend an earlier flush.
- Pthread reader and writer acquisition maps EBUSY on a poll to would_block
  and ETIMEDOUT on a timed wait to timeout. Other native failures return
  unknown. Emulated reader/writer locks also distinguish polls and expiry.
- Zephyr 4.4 kernels between commits 924874baefa and 5c6c6837cc4 leave the
  mutex unlocked after condition expiry. The Zephyr module checks the
  kernel source for conditional or unconditional reacquisition, including
  vendor backports. Standalone builds and unrecognized source use the
  version fallback from 4.3.99 inclusive to 4.4.99 exclusive. Define
  `OSAL_ZEPHYR_CONDVAR_TIMEOUT_RELOCKED` for a fixed vendor kernel when the
  fallback would relock unnecessarily. Polling retains ownership directly.
  The native simulator checks that one unlock restores access for a second
  thread after a timeout.

## Validation scope

Linux and POSIX hosted tests inject spurious wakes and interrupted sleeps,
check mutex contention and verify ownership after failed condition waits.
The shared queue and semaphore checks also run under FreeRTOS, Zephyr,
ThreadX and the hosted bare-metal scheduler. The mutex contention probe
runs on Linux, POSIX, FreeRTOS and Zephyr. ThreadX uses a separate worker
completion handshake. These checks cover ordinary contention and expiry.
Native reset and deletion paths and the other backend rows still require
target verification. The release guarantee remains limited to the profiles
in the [release contract](RELEASE_CONTRACT.md).
