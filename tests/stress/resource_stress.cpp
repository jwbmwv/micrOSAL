// SPDX-License-Identifier: Apache-2.0
#include <osal/mutex.hpp>
#include <osal/queue.hpp>
#include <osal/semaphore.hpp>
#include <osal/thread.hpp>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace
{

constexpr std::uint32_t item_count = 200'000U;
constexpr std::uint32_t end_marker = item_count + 1U;

struct transfer_state
{
    osal::queue<std::uint32_t, 64U> queue{};
    std::atomic<bool>               cancelled{false};
    bool                            producer_ok{true};
    bool                            consumer_ok{true};
    std::uint64_t                   sum{};
};

void produce(void* argument)
{
    auto& state = *static_cast<transfer_state*>(argument);
    for (std::uint32_t value = 1U; value <= item_count; ++value)
    {
        if (state.cancelled.load(std::memory_order_acquire) || !state.queue.send_for(value, osal::milliseconds{1'000}))
        {
            state.producer_ok = false;
            state.cancelled.store(true, std::memory_order_release);
            return;
        }
    }

    if (!state.queue.send_for(end_marker, osal::milliseconds{1'000}))
    {
        state.producer_ok = false;
        state.cancelled.store(true, std::memory_order_release);
    }
}

void consume(void* argument)
{
    auto&         state    = *static_cast<transfer_state*>(argument);
    std::uint32_t expected = 1U;
    std::uint32_t value{};
    while (!state.cancelled.load(std::memory_order_acquire))
    {
        if (!state.queue.receive_for(value, osal::milliseconds{100}))
        {
            continue;
        }
        if (value == end_marker)
        {
            state.consumer_ok = expected == item_count + 1U;
            return;
        }
        if (value != expected)
        {
            state.consumer_ok = false;
            state.cancelled.store(true, std::memory_order_release);
            return;
        }
        state.sum += value;
        ++expected;
    }
    state.consumer_ok = false;
}

bool stress_resource_lifecycle()
{
    for (std::uint32_t iteration = 0U; iteration < 10'000U; ++iteration)
    {
        osal::mutex mutex;
        if (!mutex.valid() || !mutex.checked_lock().ok() || !mutex.checked_unlock().ok() || !mutex.close().ok())
        {
            return false;
        }

        osal::semaphore semaphore{osal::semaphore_type::binary, 0U};
        if (!semaphore.valid() || !semaphore.checked_give().ok() || !semaphore.checked_take().ok() ||
            !semaphore.close().ok())
        {
            return false;
        }
    }
    return true;
}

}  // namespace

int main()
{
    transfer_state state{};
    if (!state.queue.valid())
    {
        std::fputs("stress queue initialization failed\n", stderr);
        return 1;
    }

    osal::thread              consumer;
    const osal::thread_config consumer_config{
        .entry = consume,
        .arg   = &state,
        .name  = "stress-consumer",
    };
    if (!consumer.create(consumer_config).ok())
    {
        std::fputs("stress consumer creation failed\n", stderr);
        return 1;
    }

    osal::thread              producer;
    const osal::thread_config producer_config{
        .entry = produce,
        .arg   = &state,
        .name  = "stress-producer",
    };
    if (!producer.create(producer_config).ok())
    {
        state.cancelled.store(true, std::memory_order_release);
        if (!consumer.join().ok())
        {
            std::abort();
        }
        std::fputs("stress producer creation failed\n", stderr);
        return 1;
    }

    const osal::result producer_joined = producer.join();
    const osal::result consumer_joined = consumer.join();
    if (!producer_joined.ok() || !consumer_joined.ok())
    {
        std::abort();
    }
    const std::uint64_t expected_sum = (static_cast<std::uint64_t>(item_count) * (item_count + 1U)) / 2U;
    if (!state.producer_ok || !state.consumer_ok || state.sum != expected_sum || !stress_resource_lifecycle())
    {
        std::fputs("resource stress checks failed\n", stderr);
        return 1;
    }

    std::printf("transferred %u ordered queue items and completed 10000 mutex/semaphore lifecycles\n", item_count);
    return 0;
}
