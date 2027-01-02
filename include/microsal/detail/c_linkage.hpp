// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

#pragma once

#ifndef MICROSAL_DETAIL_C_LINKAGE_HPP
#define MICROSAL_DETAIL_C_LINKAGE_HPP

#if defined(__clang__)
#define OSAL_DETAIL_C_LINKAGE_WARNING_DISABLE \
    _Pragma("clang diagnostic push") _Pragma("clang diagnostic ignored \"-Wreturn-type-c-linkage\"")
#define OSAL_DETAIL_C_LINKAGE_WARNING_RESTORE _Pragma("clang diagnostic pop")
#else
#define OSAL_DETAIL_C_LINKAGE_WARNING_DISABLE
#define OSAL_DETAIL_C_LINKAGE_WARNING_RESTORE
#endif

#endif  // MICROSAL_DETAIL_C_LINKAGE_HPP
