// SPDX-License-Identifier: Apache-2.0
/// @file semihost.h
/// @brief Semihosting console and exit helpers for the QEMU embOS harness.
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

    void                           semihost_write(const char* text);
    void                           semihost_write_u32(uint32_t value);
    __attribute__((noreturn)) void semihost_exit(int success);

#ifdef __cplusplus
}
#endif
