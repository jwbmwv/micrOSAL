# Representative RAM measurements

Run `scripts/measure_object_ram.sh` from the repository with Bash, GNU
binutils, a host C++ compiler, and the GNU Arm Embedded toolchain installed.
The script compiles an isolated translation unit per backend and reads the
sizes of byte arrays dimensioned by `sizeof` with `nm -S`. It includes private
backend types directly so the library needs no instrumentation.

These samples use C++20, -O2, no RTTI or exceptions, diagnostics off,
32-bit OSAL ticks and default pool counts. The x86-64 Linux build used
GCC 13.3.0 and 64-bit native ticks for Linux and POSIX. Both bare-metal
builds used 32-bit native ticks. The ARM build used GCC 13.2.1 with
`-mcpu=cortex-m4 -mthumb`. All figures are bytes.

## Application objects and hosted allocations

| C++ object | x86-64 wrapper, all three profiles | Cortex-M4 bare-metal wrapper | Linux backend allocation | POSIX backend allocation |
| --- | ---: | ---: | ---: | ---: |
| mutex | 16 | 12 | 40 | 40 |
| semaphore | 16 | 12 | 40 | 40 |
| queue&lt;uint32_t, 16&gt; | 80 | 76 | 192 | 192 |
| timer | 16 | 12 | 72 | 128 |
| thread | 16 | 12 | 16 + 8 | 16 + 8 |
| work_queue | 16 | 12 | 208 + 16 × depth | 208 + 16 × depth |

The queue wrapper includes 64 bytes of payload. A Linux instance therefore
accounts for 272 bytes before allocator overhead. The thread figures separate
the startup context from the thread ID. Their lifetimes differ. The work
queue ring is allocated separately. The worker records the distance to the
earliest flush target in the former waiter count field. The hosted control
remains 208 bytes and needs no per-flush allocation. Budget thread stacks, timer and worker
threads, allocator metadata, kernel resources and alignment between objects
separately. The table measures layout and allocation requests, not peak RSS.

## Bare-metal backend arrays

| Array | Slots | x86-64 | Cortex-M4 |
| --- | ---: | ---: | ---: |
| bm_mutex_pool | 8 | 8 | 8 |
| bm_sem_pool | 8 | 64 | 64 |
| bm_queue_pool | 4 | 192 | 96 |
| bm_timer_pool | 8 | 256 | 192 |
| bm_tasks | 8 | 320 | 160 |
| **Selected arrays** | | **840** | **520** |

Count a retained array once per image, then add each application wrapper.
For example, four Cortex-M4 queues of the type above account for 304 bytes
of wrappers plus 96 bytes of queue slots. Occupancy bits, other pools,
scheduler state, stacks and linker padding are additional costs. Production
bare-metal thread creation is unsupported. The linker may discard unused
arrays, including task storage. Check the final map and stack high-water
marks on the deployed system before setting a RAM budget.

### Shared emulation arrays

The default bare-metal Cortex-M4 profile reserves 448 bytes for eight emulated
memory pool controls and 1,216 bytes for four work queues. These are separate
from the selected arrays above. Both totals fell by 32 bytes after narrowing
bounded counters. The allocator uses 16-bit counters through 65,535 blocks.
Work queues select 8-bit indices through depth 255 and 16-bit indices through
65,535. Larger configurations use `size_t`. See the [size profiles](performance.md).

In the full Cortex-M4 backend, removing the separate waiter count saves
32 bytes across eight event groups. Removing the unused allocation flag
saves 64 bytes across sixteen condition variables. Both buffer types derive
usable capacity from the ring size, saving 64 bytes across sixteen buffers.
The shared slot allocator retains the original static capacities.

Budget the underlying primitives as well as their control slots. An emulated
pool consumes one mutex and one semaphore. Each emulated byte ring needs two
semaphores. An emulated condition variable or event group needs one mutex and
one semaphore per configured waiter, even when idle. With the default eight
bare-metal semaphores, one eight-waiter event group consumes the entire
semaphore budget. A barrier or read-write lock also owns its own mutex and
a condition variable. See the [configuration defaults](configuration.md).

A failed close can leave part of this budget occupied. Keep the wrapper and
its backing storage alive and retry `close()` before reusing the storage.
The checked methods use the existing ownership flags.

## ThreadX and PX5 queue storage

The default backing array reserves eight slots of 256 native words.
For ThreadX, compile the backend with `OSAL_TX_MAX_QUEUE_WORDS=64` to
limit each slot to 64 words. PX5 uses `OSAL_PX5_MAX_QUEUE_WORDS`.
Both accept 1 through 256. Set `OSAL_TX_MAX_QUEUES` or
`OSAL_PX5_MAX_QUEUES` to change the number of slots.

Each message uses `ceil(item_bytes / sizeof(ULONG))` words, up to 16.
Multiply by queue depth to size each slot for the largest required queue.
Creation returns `out_of_resources` if that product exceeds the configured
slot. Wrapper layout and inline payload storage remain unchanged.

| ThreadX Linux/GNU simulation, eight slots | Native queue array | Difference |
| --- | ---: | ---: |
| 256 words per slot | 8,192 B | baseline |
| 64 words per slot | 2,048 B | 6,144 B saved |

Both profiles passed the ThreadX SDK suite, including the exact capacity
boundary and rejection of one extra word. Reproduce with two builds of
`tests/threadx`, adding `-DCMAKE_CXX_FLAGS=-DOSAL_TX_MAX_QUEUE_WORDS=64`
to the smaller build. Compare `nm -S -C BUILD/libmicrosal.a | grep tx_queue_storage`.
This measures the array alone. PX5 uses the same formula and was not measured.
