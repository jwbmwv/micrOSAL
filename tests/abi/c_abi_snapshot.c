// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

#include <microsal/osal_c.h>
#include <stddef.h>
#include <stdio.h>

#define TYPE(type) printf("type " #type " size=%zu align=%zu\n", sizeof(type), _Alignof(type))
#define FIELD(type, field) \
    printf("field " #type "." #field " offset=%zu size=%zu\n", offsetof(type, field), sizeof(((type*)0)->field))

int main(void)
{
    TYPE(enum osal_error);
    TYPE(osal_tick_t);
    TYPE(osal_event_bits_t);
    TYPE(osal_priority_t);
    TYPE(osal_affinity_t);
    TYPE(osal_result_t);
    TYPE(osal_mutex_config);
    FIELD(osal_mutex_config, recursive);
    TYPE(osal_mutex_protocol);
    TYPE(osal_mutex_robustness);
    TYPE(osal_mutex_policy_config);
    FIELD(osal_mutex_policy_config, recursive);
    FIELD(osal_mutex_policy_config, protocol);
    FIELD(osal_mutex_policy_config, robustness);
    FIELD(osal_mutex_policy_config, priority_ceiling);
    TYPE(osal_diagnostic_resource);
    TYPE(osal_diagnostic_snapshot);
    FIELD(osal_diagnostic_snapshot, capacity);
    FIELD(osal_diagnostic_snapshot, in_use);
    FIELD(osal_diagnostic_snapshot, high_water);
    FIELD(osal_diagnostic_snapshot, attempts);
    FIELD(osal_diagnostic_snapshot, successes);
    FIELD(osal_diagnostic_snapshot, failures);
    FIELD(osal_diagnostic_snapshot, contention);
    FIELD(osal_diagnostic_snapshot, drops);
    FIELD(osal_diagnostic_snapshot, backlog);
    TYPE(osal_semaphore_config);
    FIELD(osal_semaphore_config, initial_count);
    FIELD(osal_semaphore_config, max_count);
    TYPE(osal_queue_config);
    FIELD(osal_queue_config, buffer);
    FIELD(osal_queue_config, item_size);
    FIELD(osal_queue_config, capacity);
    TYPE(osal_thread_config);
    FIELD(osal_thread_config, entry);
    FIELD(osal_thread_config, arg);
    FIELD(osal_thread_config, priority);
    FIELD(osal_thread_config, affinity);
    FIELD(osal_thread_config, stack);
    FIELD(osal_thread_config, stack_bytes);
    FIELD(osal_thread_config, name);
    TYPE(osal_timer_config);
    FIELD(osal_timer_config, name);
    FIELD(osal_timer_config, callback);
    FIELD(osal_timer_config, arg);
    FIELD(osal_timer_config, period_ticks);
    FIELD(osal_timer_config, auto_reload);
    TYPE(osal_work_queue_config);
    FIELD(osal_work_queue_config, stack);
    FIELD(osal_work_queue_config, stack_bytes);
    FIELD(osal_work_queue_config, depth);
    FIELD(osal_work_queue_config, name);
    TYPE(osal_memory_pool_config);
    FIELD(osal_memory_pool_config, buffer);
    FIELD(osal_memory_pool_config, buf_bytes);
    FIELD(osal_memory_pool_config, block_size);
    FIELD(osal_memory_pool_config, block_count);
    FIELD(osal_memory_pool_config, name);
    TYPE(osal_stream_buffer_config);
    FIELD(osal_stream_buffer_config, buffer);
    FIELD(osal_stream_buffer_config, capacity);
    FIELD(osal_stream_buffer_config, trigger_level);
    TYPE(osal_message_buffer_config);
    FIELD(osal_message_buffer_config, buffer);
    FIELD(osal_message_buffer_config, capacity);
    TYPE(osal_mutex_handle);
    FIELD(osal_mutex_handle, native);
    TYPE(osal_semaphore_handle);
    FIELD(osal_semaphore_handle, native);
    TYPE(osal_queue_handle);
    FIELD(osal_queue_handle, native);
    TYPE(osal_thread_handle);
    FIELD(osal_thread_handle, native);
    TYPE(osal_timer_handle);
    FIELD(osal_timer_handle, native);
    TYPE(osal_event_flags_handle);
    FIELD(osal_event_flags_handle, native);
    TYPE(osal_condvar_handle);
    FIELD(osal_condvar_handle, native);
    TYPE(osal_work_queue_handle);
    FIELD(osal_work_queue_handle, native);
    TYPE(osal_memory_pool_handle);
    FIELD(osal_memory_pool_handle, native);
    TYPE(osal_rwlock_handle);
    FIELD(osal_rwlock_handle, native);
    TYPE(osal_stream_buffer_handle);
    FIELD(osal_stream_buffer_handle, native);
    TYPE(osal_message_buffer_handle);
    FIELD(osal_message_buffer_handle, native);
    TYPE(osal_notification_config);
    FIELD(osal_notification_config, values);
    FIELD(osal_notification_config, pending);
    FIELD(osal_notification_config, slot_count);
    TYPE(osal_notification_handle);
    FIELD(osal_notification_handle, mutex);
    FIELD(osal_notification_handle, condvar);
    FIELD(osal_notification_handle, values);
    FIELD(osal_notification_handle, pending);
    FIELD(osal_notification_handle, slot_count);
    FIELD(osal_notification_handle, valid);
    TYPE(osal_delayable_work_config);
    // NOLINTNEXTLINE(bugprone-sizeof-expression): the ABI stores the queue pointer, not the pointee.
    FIELD(osal_delayable_work_config, queue);
    FIELD(osal_delayable_work_config, func);
    FIELD(osal_delayable_work_config, arg);
    FIELD(osal_delayable_work_config, name);
    TYPE(osal_delayable_work_handle);
    FIELD(osal_delayable_work_handle, timer);
    FIELD(osal_delayable_work_handle, mutex);
    FIELD(osal_delayable_work_handle, condvar);
    // NOLINTNEXTLINE(bugprone-sizeof-expression): the ABI stores the queue pointer, not the pointee.
    FIELD(osal_delayable_work_handle, queue);
    FIELD(osal_delayable_work_handle, func);
    FIELD(osal_delayable_work_handle, arg);
    FIELD(osal_delayable_work_handle, dispatch_error);
    FIELD(osal_delayable_work_handle, state);
    FIELD(osal_delayable_work_handle, start_low);
    FIELD(osal_delayable_work_handle, start_high);
    FIELD(osal_delayable_work_handle, delay_low);
    FIELD(osal_delayable_work_handle, delay_high);
    FIELD(osal_delayable_work_handle, dispatch_failed);
    FIELD(osal_delayable_work_handle, valid);
    TYPE(osal_tls_key_handle);
    FIELD(osal_tls_key_handle, key);
    FIELD(osal_tls_key_handle, valid);
    TYPE(osal_monotonic_deadline);
    FIELD(osal_monotonic_deadline, expiry_ms);
    TYPE(osal_high_resolution_deadline);
    FIELD(osal_high_resolution_deadline, expiry_ns);

    printf("enum osal_error OSAL_OK=%d OSAL_TIMEOUT=%d OSAL_WOULD_BLOCK=%d OSAL_INVALID_ARGUMENT=%d "
           "OSAL_NOT_SUPPORTED=%d OSAL_OUT_OF_RESOURCES=%d OSAL_PERMISSION_DENIED=%d "
           "OSAL_ALREADY_EXISTS=%d OSAL_NOT_INITIALIZED=%d OSAL_OVERFLOW=%d OSAL_UNDERFLOW=%d "
           "OSAL_DEADLOCK_DETECTED=%d OSAL_NOT_OWNER=%d OSAL_ISR_INVALID=%d OSAL_BARRIER_SERIAL=%d "
           "OSAL_OWNER_DIED=%d OSAL_NOT_RECOVERABLE=%d OSAL_CANCELLED=%d OSAL_UNKNOWN=%d\n",
           OSAL_OK, OSAL_TIMEOUT, OSAL_WOULD_BLOCK, OSAL_INVALID_ARGUMENT, OSAL_NOT_SUPPORTED, OSAL_OUT_OF_RESOURCES,
           OSAL_PERMISSION_DENIED, OSAL_ALREADY_EXISTS, OSAL_NOT_INITIALIZED, OSAL_OVERFLOW, OSAL_UNDERFLOW,
           OSAL_DEADLOCK_DETECTED, OSAL_NOT_OWNER, OSAL_ISR_INVALID, OSAL_BARRIER_SERIAL, OSAL_OWNER_DIED,
           OSAL_NOT_RECOVERABLE, OSAL_CANCELLED, OSAL_UNKNOWN);
    printf("enum osal_mutex_protocol OSAL_MUTEX_NATIVE_DEFAULT=%d OSAL_MUTEX_PROTOCOL_NONE=%d "
           "OSAL_MUTEX_PRIORITY_INHERITANCE=%d OSAL_MUTEX_PRIORITY_CEILING=%d\n",
           OSAL_MUTEX_NATIVE_DEFAULT, OSAL_MUTEX_PROTOCOL_NONE, OSAL_MUTEX_PRIORITY_INHERITANCE,
           OSAL_MUTEX_PRIORITY_CEILING);
    printf("enum osal_mutex_robustness OSAL_MUTEX_NON_ROBUST=%d OSAL_MUTEX_ROBUST=%d\n", OSAL_MUTEX_NON_ROBUST,
           OSAL_MUTEX_ROBUST);
    printf("enum osal_diagnostic_resource OSAL_DIAGNOSTIC_MUTEX=%d OSAL_DIAGNOSTIC_SEMAPHORE=%d "
           "OSAL_DIAGNOSTIC_QUEUE=%d OSAL_DIAGNOSTIC_THREAD=%d OSAL_DIAGNOSTIC_TIMER=%d "
           "OSAL_DIAGNOSTIC_WORK_QUEUE=%d OSAL_DIAGNOSTIC_EMULATED_MEMORY_POOL=%d "
           "OSAL_DIAGNOSTIC_EMULATED_WORK_QUEUE=%d\n",
           OSAL_DIAGNOSTIC_MUTEX, OSAL_DIAGNOSTIC_SEMAPHORE, OSAL_DIAGNOSTIC_QUEUE, OSAL_DIAGNOSTIC_THREAD,
           OSAL_DIAGNOSTIC_TIMER, OSAL_DIAGNOSTIC_WORK_QUEUE, OSAL_DIAGNOSTIC_EMULATED_MEMORY_POOL,
           OSAL_DIAGNOSTIC_EMULATED_WORK_QUEUE);
    printf("enum osal_notification_action OSAL_NOTIFICATION_SET_BITS=%d OSAL_NOTIFICATION_INCREMENT=%d "
           "OSAL_NOTIFICATION_OVERWRITE=%d OSAL_NOTIFICATION_NO_OVERWRITE=%d\n",
           OSAL_NOTIFICATION_SET_BITS, OSAL_NOTIFICATION_INCREMENT, OSAL_NOTIFICATION_OVERWRITE,
           OSAL_NOTIFICATION_NO_OVERWRITE);
    printf("constant OSAL_WAIT_FOREVER=%u OSAL_NO_WAIT=%u OSAL_PRIORITY_LOWEST=%d "
           "OSAL_PRIORITY_NORMAL=%d OSAL_PRIORITY_HIGHEST=%d OSAL_AFFINITY_ANY=%u "
           "OSAL_MSG_HEADER_BYTES=%u\n",
           (unsigned)OSAL_WAIT_FOREVER, (unsigned)OSAL_NO_WAIT, OSAL_PRIORITY_LOWEST, OSAL_PRIORITY_NORMAL,
           OSAL_PRIORITY_HIGHEST, OSAL_AFFINITY_ANY, OSAL_MSG_HEADER_BYTES);
    return 0;
}

#undef FIELD
#undef TYPE
