/* SPDX-FileCopyrightText: 2026 James Baldwin */
/* SPDX-License-Identifier: Apache-2.0 */

/* QEMU mps2-an385 (Cortex-M3): 4 MB code SRAM at 0x0, 4 MB data SRAM at 0x20000000. */
MEMORY
{
    FLASH (rx)  : ORIGIN = 0x00000000, LENGTH = 4M
    RAM   (rwx) : ORIGIN = 0x20000000, LENGTH = 4M
}

ENTRY(Reset_Handler)

SECTIONS
{
    .text :
    {
        KEEP(*(.vectors))
        *(.text*)
        *(.rodata*)
        . = ALIGN(4);
        __preinit_array_start = .;
        KEEP(*(.preinit_array))
        __preinit_array_end = .;
        __init_array_start = .;
        KEEP(*(SORT(.init_array.*)))
        KEEP(*(.init_array))
        __init_array_end = .;
        __fini_array_start = .;
        KEEP(*(.fini_array))
        __fini_array_end = .;
    } > FLASH

    .ARM.exidx : { *(.ARM.exidx*) } > FLASH

    __data_load__ = LOADADDR(.data);
    .data : ALIGN(4)
    {
        __data_start__ = .;
        *(.data*)
        . = ALIGN(4);
        __data_end__ = .;
    } > RAM AT > FLASH

    .bss (NOLOAD) : ALIGN(4)
    {
        __bss_start__ = .;
        *(.bss*)
        *(COMMON)
        . = ALIGN(4);
        __bss_end__ = .;
    } > RAM

    .heap (NOLOAD) : ALIGN(8)
    {
        end = .;
        . += 64K;
    } > RAM

    .stack (NOLOAD) : ALIGN(8)
    {
        __stack_start__ = .;
        . += 8K;
        __stack_end__ = .;
    } > RAM
}
