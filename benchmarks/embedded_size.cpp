// SPDX-License-Identifier: Apache-2.0
// Link-only Cortex-M4 workload. Volatile I/O keeps the application observable under LTO.
#include <osal/event_flags.hpp>
#include <osal/queue.hpp>

namespace
{
volatile std::uint32_t input;
volatile std::uint32_t output;
}  // namespace

extern "C" void microsal_size_entry()
{
    osal::queue<std::uint32_t, 4> queue;
    osal::event_flags             flags;
    const std::uint32_t           value = input;
    std::uint32_t                 received{};
    if (queue.try_send(value) && flags.set(1U).ok() && flags.wait_any(1U, nullptr, true, osal::milliseconds{10}).ok() &&
        queue.try_receive(received))
    {
        output = received;
    }
}
