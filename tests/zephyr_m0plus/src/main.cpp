// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

#include <microsal/mutex.hpp>
#include <microsal/queue.hpp>
#include <microsal/semaphore.hpp>

#include <cstdint>

int main()
{
    microsal::mutex                    mutex;
    microsal::semaphore                semaphore{microsal::semaphore_type::binary, 0U};
    microsal::queue<std::uint32_t, 2U> queue;

    if (!mutex.valid() || !semaphore.valid() || !queue.valid())
    {
        return 1;
    }

    const microsal::result lock_status = mutex.checked_lock(microsal::milliseconds{0});
    if (lock_status.ok())
    {
        (void)mutex.checked_unlock();
    }
    (void)semaphore.checked_give();
    (void)queue.try_send(1U);
    return 0;
}
