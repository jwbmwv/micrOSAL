# Compile-Time Pool and Capacity Configuration

This reference is generated from overridable `#ifndef OSAL_*` defaults in `src/`.
Define an override consistently when compiling the backend; these settings are
not runtime controls. Zephyr entries may use Kconfig values when built as a module.

| Macro | Default expression(s) | Defined in |
| --- | --- | --- |
| `OSAL_BAREMETAL_MAX_TASKS` | `8` | [`src/bare_metal/bare_metal_backend.cpp`](../src/bare_metal/bare_metal_backend.cpp) |
| `OSAL_BM_MAX_MUTEXES` | `8` | [`src/bare_metal/bare_metal_backend.cpp`](../src/bare_metal/bare_metal_backend.cpp) |
| `OSAL_BM_MAX_QUEUES` | `4` | [`src/bare_metal/bare_metal_backend.cpp`](../src/bare_metal/bare_metal_backend.cpp) |
| `OSAL_BM_MAX_SEMS` | `8` | [`src/bare_metal/bare_metal_backend.cpp`](../src/bare_metal/bare_metal_backend.cpp) |
| `OSAL_BM_MAX_TIMERS` | `8` | [`src/bare_metal/bare_metal_backend.cpp`](../src/bare_metal/bare_metal_backend.cpp) |
| `OSAL_CMSIS1_MAX_EVENTS` | `8` | [`src/cmsis_rtos/cmsis_rtos_backend.cpp`](../src/cmsis_rtos/cmsis_rtos_backend.cpp) |
| `OSAL_CMSIS1_MAX_MUTEXES` | `16` | [`src/cmsis_rtos/cmsis_rtos_backend.cpp`](../src/cmsis_rtos/cmsis_rtos_backend.cpp) |
| `OSAL_CMSIS1_MAX_POOLS` | `4` | [`src/cmsis_rtos/cmsis_rtos_backend.cpp`](../src/cmsis_rtos/cmsis_rtos_backend.cpp) |
| `OSAL_CMSIS1_MAX_QUEUES` | `8` | [`src/cmsis_rtos/cmsis_rtos_backend.cpp`](../src/cmsis_rtos/cmsis_rtos_backend.cpp) |
| `OSAL_CMSIS1_MAX_SEMS` | `16` | [`src/cmsis_rtos/cmsis_rtos_backend.cpp`](../src/cmsis_rtos/cmsis_rtos_backend.cpp) |
| `OSAL_CMSIS1_MAX_THREADS` | `8` | [`src/cmsis_rtos/cmsis_rtos_backend.cpp`](../src/cmsis_rtos/cmsis_rtos_backend.cpp) |
| `OSAL_CMSIS1_MAX_TIMERS` | `8` | [`src/cmsis_rtos/cmsis_rtos_backend.cpp`](../src/cmsis_rtos/cmsis_rtos_backend.cpp) |
| `OSAL_CMSIS2_MAX_EVENTS` | `8` | [`src/cmsis_rtos2/cmsis_rtos2_backend.cpp`](../src/cmsis_rtos2/cmsis_rtos2_backend.cpp) |
| `OSAL_CMSIS2_MAX_MUTEXES` | `16` | [`src/cmsis_rtos2/cmsis_rtos2_backend.cpp`](../src/cmsis_rtos2/cmsis_rtos2_backend.cpp) |
| `OSAL_CMSIS2_MAX_POOLS` | `4` | [`src/cmsis_rtos2/cmsis_rtos2_backend.cpp`](../src/cmsis_rtos2/cmsis_rtos2_backend.cpp) |
| `OSAL_CMSIS2_MAX_QUEUES` | `8` | [`src/cmsis_rtos2/cmsis_rtos2_backend.cpp`](../src/cmsis_rtos2/cmsis_rtos2_backend.cpp) |
| `OSAL_CMSIS2_MAX_SEMS` | `16` | [`src/cmsis_rtos2/cmsis_rtos2_backend.cpp`](../src/cmsis_rtos2/cmsis_rtos2_backend.cpp) |
| `OSAL_CMSIS2_MAX_THREADS` | `8` | [`src/cmsis_rtos2/cmsis_rtos2_backend.cpp`](../src/cmsis_rtos2/cmsis_rtos2_backend.cpp) |
| `OSAL_CMSIS2_MAX_TIMERS` | `8` | [`src/cmsis_rtos2/cmsis_rtos2_backend.cpp`](../src/cmsis_rtos2/cmsis_rtos2_backend.cpp) |
| `OSAL_CONDVAR_MAX_WAITERS` | `8U` | [`src/common/emulated_condvar.inl`](../src/common/emulated_condvar.inl) |
| `OSAL_EMULATED_BARRIER_POOL_SIZE` | `8U` | [`src/common/emulated_barrier.inl`](../src/common/emulated_barrier.inl) |
| `OSAL_EMULATED_CONDVAR_POOL_SIZE` | `16U` | [`src/common/emulated_condvar.inl`](../src/common/emulated_condvar.inl) |
| `OSAL_EMULATED_EVENT_FLAGS_POOL_SIZE` | `8U` | [`src/common/emulated_event_flags.inl`](../src/common/emulated_event_flags.inl) |
| `OSAL_EMULATED_MESSAGE_BUFFER_POOL_SIZE` | `8U` | [`src/common/emulated_message_buffer.inl`](../src/common/emulated_message_buffer.inl) |
| `OSAL_EMULATED_MPOOL_MAX_BLOCKS` | `256U` | [`src/common/emulated_memory_pool.inl`](../src/common/emulated_memory_pool.inl) |
| `OSAL_EMULATED_MPOOL_MAX_PROBE_TICKS` | `16U` | [`src/common/emulated_memory_pool.inl`](../src/common/emulated_memory_pool.inl) |
| `OSAL_EMULATED_MPOOL_POOL_SIZE` | `8U` | [`src/common/emulated_memory_pool.inl`](../src/common/emulated_memory_pool.inl) |
| `OSAL_EMULATED_RWLOCK_POOL_SIZE` | `8U` | [`src/common/emulated_rwlock.inl`](../src/common/emulated_rwlock.inl) |
| `OSAL_EMULATED_STREAM_BUFFER_POOL_SIZE` | `8U` | [`src/common/emulated_stream_buffer.inl`](../src/common/emulated_stream_buffer.inl) |
| `OSAL_EMULATED_WQ_MAX_DEPTH` | `32U` | [`src/common/emulated_work_queue.inl`](../src/common/emulated_work_queue.inl) |
| `OSAL_EMULATED_WQ_POOL_SIZE` | `4U` | [`src/common/emulated_work_queue.inl`](../src/common/emulated_work_queue.inl) |
| `OSAL_EVENT_FLAGS_MAX_WAITERS` | `8U` | [`src/common/emulated_event_flags.inl`](../src/common/emulated_event_flags.inl) |
| `OSAL_FREERTOS_MAX_EVENT_GROUPS` | `8` | [`src/freertos/freertos_backend.cpp`](../src/freertos/freertos_backend.cpp) |
| `OSAL_FREERTOS_MAX_MESSAGE_BUFFERS` | `8` | [`src/freertos/freertos_backend.cpp`](../src/freertos/freertos_backend.cpp) |
| `OSAL_FREERTOS_MAX_MUTEXES` | `16` | [`src/freertos/freertos_backend.cpp`](../src/freertos/freertos_backend.cpp) |
| `OSAL_FREERTOS_MAX_QUEUES` | `8` | [`src/freertos/freertos_backend.cpp`](../src/freertos/freertos_backend.cpp) |
| `OSAL_FREERTOS_MAX_SEMAPHORES` | `16` | [`src/freertos/freertos_backend.cpp`](../src/freertos/freertos_backend.cpp) |
| `OSAL_FREERTOS_MAX_STREAM_BUFFERS` | `8` | [`src/freertos/freertos_backend.cpp`](../src/freertos/freertos_backend.cpp) |
| `OSAL_FREERTOS_MAX_THREADS` | `8` | [`src/freertos/freertos_backend.cpp`](../src/freertos/freertos_backend.cpp) |
| `OSAL_FREERTOS_MAX_TIMERS` | `8` | [`src/freertos/freertos_backend.cpp`](../src/freertos/freertos_backend.cpp) |
| `OSAL_NUTTX_MAX_WORK_ITEMS` | `32U` | [`src/nuttx/nuttx_work_queue.inl`](../src/nuttx/nuttx_work_queue.inl) |
| `OSAL_NUTTX_MAX_WORK_QUEUES` | `4U` | [`src/nuttx/nuttx_work_queue.inl`](../src/nuttx/nuttx_work_queue.inl) |
| `OSAL_NX_MAX_SEMS` | `64` | [`src/nuttx/nuttx_backend.cpp`](../src/nuttx/nuttx_backend.cpp) |
| `OSAL_PX5_MAX_QUEUES` | `8` | [`src/px5/px5_backend.cpp`](../src/px5/px5_backend.cpp) |
| `OSAL_PX5_MAX_QUEUE_WORDS` | `256` | [`src/px5/px5_backend.cpp`](../src/px5/px5_backend.cpp) |
| `OSAL_TX_MAX_QUEUES` | `8` | [`src/threadx/threadx_backend.cpp`](../src/threadx/threadx_backend.cpp) |
| `OSAL_TX_MAX_QUEUE_WORDS` | `256` | [`src/threadx/threadx_backend.cpp`](../src/threadx/threadx_backend.cpp) |
| `OSAL_VX_MAX_SEMS` | `64` | [`src/vxworks/vxworks_backend.cpp`](../src/vxworks/vxworks_backend.cpp) |
| `OSAL_ZEPHYR_MAX_CONDVARS` | `16` / `CONFIG_MICRO_OSAL_CONDVAR_MAX` | [`src/zephyr/zephyr_backend.cpp`](../src/zephyr/zephyr_backend.cpp) |
| `OSAL_ZEPHYR_MAX_EVENTS` | `8` / `CONFIG_MICRO_OSAL_EVENT_FLAGS_MAX` | [`src/zephyr/zephyr_backend.cpp`](../src/zephyr/zephyr_backend.cpp) |
| `OSAL_ZEPHYR_MAX_MUTEXES` | `16` / `CONFIG_MICRO_OSAL_MUTEX_MAX` | [`src/zephyr/zephyr_backend.cpp`](../src/zephyr/zephyr_backend.cpp) |
| `OSAL_ZEPHYR_MAX_QUEUES` | `8` / `CONFIG_MICRO_OSAL_QUEUE_MAX` | [`src/zephyr/zephyr_backend.cpp`](../src/zephyr/zephyr_backend.cpp) |
| `OSAL_ZEPHYR_MAX_SEMS` | `16` / `CONFIG_MICRO_OSAL_SEMAPHORE_MAX` | [`src/zephyr/zephyr_backend.cpp`](../src/zephyr/zephyr_backend.cpp) |
| `OSAL_ZEPHYR_MAX_SPINLOCKS` | `8U` | [`src/zephyr/zephyr_spinlock.inl`](../src/zephyr/zephyr_spinlock.inl) |
| `OSAL_ZEPHYR_MAX_THREADS` | `8` / `CONFIG_MICRO_OSAL_THREAD_MAX` | [`src/zephyr/zephyr_backend.cpp`](../src/zephyr/zephyr_backend.cpp) |
| `OSAL_ZEPHYR_MAX_TIMERS` | `8` / `CONFIG_MICRO_OSAL_TIMER_MAX` | [`src/zephyr/zephyr_backend.cpp`](../src/zephyr/zephyr_backend.cpp) |
| `OSAL_ZEPHYR_MAX_WORK_QUEUES` | `4` / `CONFIG_MICRO_OSAL_WORK_QUEUE_MAX` | [`src/zephyr/zephyr_backend.cpp`](../src/zephyr/zephyr_backend.cpp) |
| `OSAL_ZEPHYR_WQ_MAX_DEPTH` | `32` / `CONFIG_MICRO_OSAL_WORK_QUEUE_DEPTH` | [`src/zephyr/zephyr_backend.cpp`](../src/zephyr/zephyr_backend.cpp) |

Generated by `python3 scripts/configuration_docs.py`.
