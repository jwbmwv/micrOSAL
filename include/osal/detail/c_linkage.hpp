// SPDX-License-Identifier: Apache-2.0
#pragma once

#if defined(__clang__)
#define OSAL_DETAIL_C_LINKAGE_WARNING_DISABLE \
    _Pragma("clang diagnostic push") _Pragma("clang diagnostic ignored \"-Wreturn-type-c-linkage\"")
#define OSAL_DETAIL_C_LINKAGE_WARNING_RESTORE _Pragma("clang diagnostic pop")
#else
#define OSAL_DETAIL_C_LINKAGE_WARNING_DISABLE
#define OSAL_DETAIL_C_LINKAGE_WARNING_RESTORE
#endif
