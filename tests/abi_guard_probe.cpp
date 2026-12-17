// SPDX-License-Identifier: Apache-2.0
#include <osal/version.hpp>

// Simulate a consumer compiled against another release of the same headers.
#if defined(OSAL_ABI_PROBE_OTHER_MINOR)
#undef MICRO_OSAL_VERSION_MINOR
#define MICRO_OSAL_VERSION_MINOR (osal::version().minor + 1U)
#elif defined(OSAL_ABI_PROBE_OTHER_MAJOR)
#undef MICRO_OSAL_VERSION_MAJOR
#define MICRO_OSAL_VERSION_MAJOR (osal::version().major + 1U)
#endif

#include <osal/message_buffer.hpp>
#include <osal/osal.hpp>

#if !defined(OSAL_ABI_GUARD_PROBE_NO_MAIN)
int main()
{
    return 0;
}
#endif
