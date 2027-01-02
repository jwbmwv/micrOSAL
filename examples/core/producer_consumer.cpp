// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

#include <microsal/queue.hpp>
#include <microsal/thread.hpp>

#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace
{

struct consumer_state
{
    microsal::queue<std::uint32_t, 4U>* queue{};
    std::uint64_t                       sum{};
    bool                                received_end{};
    microsal::result                    status{};
};

void consume(void* argument)
{
    auto& state = *static_cast<consumer_state*>(argument);
    for (;;)
    {
        std::uint32_t value{};
        state.status = state.queue->receive(value);
        if (!state.status.ok())
        {
            return;
        }
        if (value == 0U)
        {
            state.received_end = true;
            return;
        }
        state.sum += value;
    }
}

}  // namespace

int main()
{
    microsal::queue<std::uint32_t, 4U> queue;
    consumer_state                     state{&queue};
    microsal::thread                   consumer;
    const microsal::thread_config      config{
             .entry = consume,
             .arg   = &state,
             .name  = "consumer",
    };

    if (!queue.valid() || !consumer.create(config).ok())
    {
        std::fputs("failed to initialize queue or consumer\n", stderr);
        return 1;
    }

    for (std::uint32_t value = 1U; value <= 5U; ++value)
    {
        if (!queue.send_for(value, microsal::milliseconds{1'000}))
        {
            std::fputs("producer failed to send an item\n", stderr);
            if (!queue.send_for(0U, microsal::milliseconds{1'000}) || !consumer.join().ok())
            {
                std::abort();
            }
            return 1;
        }
    }
    if (!queue.send_for(0U, microsal::milliseconds{1'000}))
    {
        std::fputs("producer failed to send the end marker\n", stderr);
        std::abort();
    }

    const microsal::result joined = consumer.join();
    if (!joined.ok())
    {
        std::abort();
    }
    if (!state.status.ok() || !state.received_end || state.sum != 15U)
    {
        std::fputs("consumer did not finish with the expected result\n", stderr);
        return 1;
    }

    std::printf("consumer received five items; sum=%llu\n", static_cast<unsigned long long>(state.sum));
    return 0;
}
