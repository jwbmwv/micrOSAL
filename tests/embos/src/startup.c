// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file startup.c
/// @brief Minimal QEMU mps2-an385 board support for the embOS harness: vectors, SysTick, semihosting.
#include "RTOS.h"
#include "semihost.h"

#include <stdint.h>

#define CPU_HZ 25000000u
#define TICK_HZ 1000u

#define SYST_CSR (*(volatile uint32_t*)0xE000E010u)
#define SYST_RVR (*(volatile uint32_t*)0xE000E014u)
#define SYST_CVR (*(volatile uint32_t*)0xE000E018u)
#define SCB_ICSR (*(volatile uint32_t*)0xE000ED04u)
#define SCB_SHPR3 (*(volatile uint32_t*)0xE000ED20u)

extern uint32_t __data_load__, __data_start__, __data_end__, __bss_start__, __bss_end__, __stack_end__;
extern void     __libc_init_array(void);
extern int      main(void);
extern void     PendSV_Handler(void);  // provided by the embOS library
extern void     IRQ0_Handler(void);    // provided by the test application

void* __dso_handle = 0;
void  _init(void) {}
void  _fini(void) {}

static int semihost_call(int op, const void* arg)
{
    register int         r0 __asm__("r0") = op;
    register const void* r1 __asm__("r1") = arg;
    __asm__ volatile("bkpt 0xAB" : "+r"(r0) : "r"(r1) : "memory");
    return r0;
}

void semihost_write(const char* text)
{
    (void)semihost_call(0x04, text);  // SYS_WRITE0
}

void semihost_exit(int success)
{
    // SYS_EXIT: ADP_Stopped_ApplicationExit (0x20026) makes QEMU exit 0, RunTimeErrorUnknown (0x20023) exit 1.
    (void)semihost_call(0x18, (const void*)(uintptr_t)(success ? 0x20026u : 0x20023u));
    for (;;)
    {
    }
}

void semihost_write_u32(uint32_t value)
{
    char  buf[11];
    char* p = &buf[10];
    *p      = '\0';
    do
    {
        *--p = (char)('0' + (value % 10u));
        value /= 10u;
    } while (value != 0u);
    semihost_write(p);
}

static void fault_handler(void)
{
    semihost_write("FATAL: CPU fault\n");
    semihost_exit(0);
}

void Reset_Handler(void)
{
    const uint32_t* src = &__data_load__;
    for (uint32_t* dst = &__data_start__; dst < &__data_end__;)
    {
        *dst++ = *src++;
    }
    for (uint32_t* dst = &__bss_start__; dst < &__bss_end__;)
    {
        *dst++ = 0u;
    }
    __libc_init_array();
    (void)main();
    semihost_exit(0);
}

void SysTick_Handler(void)
{
    OS_INT_EnterNestable();
    OS_TICK_Handle();
    OS_INT_LeaveNestable();
}

__attribute__((section(".vectors"), used)) static void (*const vectors[17])(void) = {
    (void (*)(void))(uintptr_t)&__stack_end__,
    Reset_Handler,
    fault_handler,  // NMI
    fault_handler,  // HardFault
    fault_handler,  // MemManage
    fault_handler,  // BusFault
    fault_handler,  // UsageFault
    0,
    0,
    0,
    0,
    fault_handler,  // SVCall
    fault_handler,  // DebugMon
    0,
    PendSV_Handler,
    SysTick_Handler,
    IRQ0_Handler,
};

static unsigned int get_tick_cycles(void)
{
    return SYST_CVR;
}

static unsigned int is_tick_pending(void)
{
    return SCB_ICSR & (1u << 26);  // PENDSTSET
}

static const OS_SYSTIMER_CONFIG systimer_config = {CPU_HZ, TICK_HZ, OS_TIMER_DOWNCOUNTING, get_tick_cycles,
                                                   is_tick_pending};

void OS_InitHW(void)
{
    OS_INT_IncDI();
    SCB_SHPR3 = (SCB_SHPR3 & 0x00FFFFFFu) | (0xE0u << 24);  // SysTick above PendSV, within embOS priority range
    SYST_RVR  = (CPU_HZ / TICK_HZ) - 1u;
    SYST_CVR  = 0u;
    SYST_CSR  = 7u;  // processor clock, interrupt, enable
    OS_TIME_ConfigSysTimer(&systimer_config);
    OS_INT_DecRI();
}

void OS_Idle(void)
{
    for (;;)
    {
    }
}

void OS_COM_Send1(OS_U8 c)
{
    (void)c;
    OS_COM_ClearTxActive();
}

void OS_Error(OS_STATUS code)
{
    semihost_write("FATAL: OS_Error ");
    semihost_write_u32((uint32_t)code);
    semihost_write("\n");
    semihost_exit(0);
}

const OS_U32 OS_JLINKMEM_BufferSize = 0u;
