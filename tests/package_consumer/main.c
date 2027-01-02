// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

#include <microsal/osal_c.h>

int main(void)
{
    osal_mutex_handle mutex = {0};
    if (osal_c_mutex_create(&mutex, 0) != OSAL_OK)
    {
        return 1;
    }

    const osal_result_t locked    = osal_c_mutex_lock(&mutex, OSAL_WAIT_FOREVER);
    const osal_result_t unlocked  = locked == OSAL_OK ? osal_c_mutex_unlock(&mutex) : locked;
    const osal_result_t destroyed = osal_c_mutex_destroy(&mutex);
    return locked == OSAL_OK && unlocked == OSAL_OK && destroyed == OSAL_OK ? 0 : 2;
}
