// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

#pragma once

#ifndef MICROSAL_TESTS_FREERTOS_ARM_TARGET_FREERTOSCONFIG_H
#define MICROSAL_TESTS_FREERTOS_ARM_TARGET_FREERTOSCONFIG_H

#include <stdint.h>

#define configUSE_PREEMPTION 1
#define configUSE_PORT_OPTIMISED_TASK_SELECTION 0
#define configUSE_TICKLESS_IDLE 0
#define configCPU_CLOCK_HZ 64000000UL
#define configTICK_RATE_HZ 1000U
#define configMAX_PRIORITIES 8U
#define configMINIMAL_STACK_SIZE 128U
#define configTOTAL_HEAP_SIZE 0U
#define configMAX_TASK_NAME_LEN 16U
#define configUSE_16_BIT_TICKS 0
#define configIDLE_SHOULD_YIELD 1
#define configUSE_MUTEXES 1
#define configUSE_RECURSIVE_MUTEXES 1
#define configUSE_COUNTING_SEMAPHORES 1
#define configUSE_TIMERS 1
#define configTIMER_TASK_PRIORITY (configMAX_PRIORITIES - 1U)
#define configTIMER_QUEUE_LENGTH 8U
#define configTIMER_TASK_STACK_DEPTH 256U
#define configSUPPORT_STATIC_ALLOCATION 1
#define configSUPPORT_DYNAMIC_ALLOCATION 0
#define configKERNEL_PROVIDED_STATIC_MEMORY 1
#define configUSE_EVENT_GROUPS 1
#define configUSE_TASK_NOTIFICATIONS 1
#define configTASK_NOTIFICATION_ARRAY_ENTRIES 1
#define configMAX_SYSCALL_INTERRUPT_PRIORITY 0x50U
#define configPRIO_BITS 4U
#define configSTACK_DEPTH_TYPE uint32_t
#define configMESSAGE_BUFFER_LENGTH_TYPE size_t
#define configUSE_TIME_SLICING 1
#define configUSE_TRACE_FACILITY 1
#define configQUEUE_REGISTRY_SIZE 0U
#define configCHECK_FOR_STACK_OVERFLOW 2
#define configUSE_MALLOC_FAILED_HOOK 0
#define configUSE_IDLE_HOOK 0
#define configUSE_TICK_HOOK 0
#define configUSE_DAEMON_TASK_STARTUP_HOOK 0
#define configUSE_CO_ROUTINES 0
#define configUSE_STATS_FORMATTING_FUNCTIONS 0
#define configUSE_APPLICATION_TASK_TAG 0
#define configUSE_NEWLIB_REENTRANT 0
#define configNUM_THREAD_LOCAL_STORAGE_POINTERS 0

#define INCLUDE_vTaskDelete 1
#define INCLUDE_vTaskSuspend 1
#define INCLUDE_vTaskPrioritySet 1
#define INCLUDE_xTaskGetSchedulerState 1
#define INCLUDE_xTimerPendFunctionCall 1
#define INCLUDE_uxTaskGetStackHighWaterMark 1

#define configASSERT(condition)       \
    do                                \
    {                                 \
        if (!(condition))             \
        {                             \
            taskDISABLE_INTERRUPTS(); \
            for (;;)                  \
            {                         \
            }                         \
        }                             \
    } while (0)

#endif  // MICROSAL_TESTS_FREERTOS_ARM_TARGET_FREERTOSCONFIG_H
