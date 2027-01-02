// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

#include <microsal/microsal.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>

namespace
{
using clock_type = std::chrono::steady_clock;
void require(bool ok)
{
    if (!ok)
    {
        std::abort();
    }
}

template<typename Operation>
void measure(const char* name, Operation operation, unsigned count = 50000U)
{
    std::array<double, 7> samples{};
    for (auto& ns : samples)
    {
        const auto start = clock_type::now();
        for (unsigned i = 0; i < count; ++i)
        {
            operation();
        }
        ns = std::chrono::duration<double, std::nano>(clock_type::now() - start).count() / count;
    }
    std::sort(samples.begin(), samples.end());
    std::printf("%s %.2f ns/op\n", name, samples[samples.size() / 2]);
}
}  // namespace

int main()
{
    constexpr microsal::milliseconds timeout{100};
    microsal::mutex                  mutex;
    microsal::semaphore              sem{microsal::semaphore_type::binary, 0U};
    microsal::queue<unsigned, 7>     queue;
    measure("timed_mutex", [&] { require(mutex.checked_lock(timeout).ok() && mutex.checked_unlock().ok()); });
    measure("timed_semaphore", [&] { require(sem.checked_give().ok() && sem.checked_take(timeout).ok()); });
    measure("queue_pair",
            [&]
            {
                unsigned value{};
                require(queue.try_send(42U) && queue.try_receive(value) && value == 42U);
            });

    alignas(16) std::array<std::uint64_t, 256> storage{};
    microsal::memory_pool      pool{storage.data(), sizeof(storage), sizeof(storage[0]), storage.size()};
    std::array<void*, 255> held{};
    for (auto& block : held)
    {
        block = pool.allocate();
        require(block != nullptr);
    }
    measure("pool_last_block",
            [&]
            {
                auto* block = pool.allocate();
                require(block && pool.deallocate(block).ok());
            });
    for (auto* block : held)
    {
        require(pool.deallocate(block).ok());
    }
    microsal::wait_set set;
    measure("wait_set_poll",
            [&]
            {
                int         ready{};
                std::size_t n{};
                require(set.wait(&ready, 1U, n, microsal::milliseconds{0}) == microsal::error_code::timeout && n == 0);
            });
    microsal::timer timer{[](void*) {}, nullptr, microsal::milliseconds{60000}};
    require(timer.start().ok());
    measure("timer_reset", [&] { require(timer.reset().ok()); }, 10000U);
    require(timer.close().ok());
    unsigned         calls{};
    microsal::work_queue worker{nullptr, 0U, 32U, "bench"};
    measure(
        "work_batch_32",
        [&]
        {
            for (unsigned j = 0; j < 32U; ++j)
            {
                require(worker.submit([](void* arg) { ++*static_cast<unsigned*>(arg); }, &calls).ok());
            }
            require(worker.flush(timeout).ok());
        },
        500U);
    require(worker.shutdown().ok() && calls == 32U * 500U * 7U);
}
