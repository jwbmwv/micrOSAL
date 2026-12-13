// SPDX-License-Identifier: Apache-2.0
#include <osal/mutex.hpp>
#include <osal/queue.hpp>
#include <osal/semaphore.hpp>

#include <cstdint>

int main()
{
    osal::mutex                    mutex;
    osal::semaphore                semaphore{osal::semaphore_type::binary, 0U};
    osal::queue<std::uint32_t, 2U> queue;

    if (!mutex.valid() || !semaphore.valid() || !queue.valid())
    {
        return 1;
    }

    const osal::result lock_status = mutex.checked_lock(osal::milliseconds{0});
    if (lock_status.ok())
    {
        (void)mutex.checked_unlock();
    }
    (void)semaphore.checked_give();
    (void)queue.try_send(1U);
    return 0;
}
