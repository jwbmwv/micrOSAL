// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

#include <microsal/mutex.hpp>
#include <microsal/semaphore.hpp>
#include <microsal/event_flags.hpp>
#include <microsal/queue.hpp>
#include <algorithm>
#include <barrier>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

namespace
{
using clock_type            = std::chrono::steady_clock;
using samples               = std::vector<std::chrono::nanoseconds>;
constexpr std::size_t count = 100'000U;

void require(bool success)
{
    if (!success)
    {
        std::fputs("Contention benchmark operation or integrity check failed\n", stderr);
        std::abort();
    }
}

void report(const char* label, samples& times, clock_type::duration elapsed)
{
    std::sort(times.begin(), times.end());
    const auto percentile = [&](std::size_t p)
    { return static_cast<long long>(times[(times.size() * p + 99U) / 100U - 1U].count()); };
    const double rate = static_cast<double>(times.size()) / std::chrono::duration<double>(elapsed).count();
    std::printf("%s: %.0f ops/s, p50 %lld ns, p95 %lld ns, p99 %lld ns, max %lld ns (%zu samples)\n", label, rate,
                percentile(50), percentile(95), percentile(99), percentile(100), times.size());
}

void mutex_contention(std::ptrdiff_t workers, const char* label)
{
    microsal::mutex mutex;
    require(mutex.valid());
    std::size_t            total = 0;
    samples                waits(static_cast<std::size_t>(workers) * count);
    clock_type::time_point start;
    std::barrier           ready(workers, [&]() noexcept { start = clock_type::now(); });
    const auto             run = [&](std::size_t offset)
    {
        ready.arrive_and_wait();
        for (std::size_t i = 0; i < count; ++i)
        {
            const auto before = clock_type::now();
            require(mutex.checked_lock().ok());
            const auto acquired = clock_type::now();
            ++total;
            require(mutex.checked_unlock().ok());
            waits[offset + i] = std::chrono::duration_cast<std::chrono::nanoseconds>(acquired - before);
        }
    };
    std::vector<std::thread> threads;
    for (std::size_t i = 1; i < static_cast<std::size_t>(workers); ++i)
    {
        threads.emplace_back(run, i * count);
    }
    run(0);
    for (auto& thread : threads)
    {
        thread.join();
    }
    const auto elapsed = clock_type::now() - start;
    require(total == waits.size());
    report(label, waits, elapsed);
}

template<typename Operation>
void measure(const char* label, Operation operation)
{
    samples    latency(count);
    const auto start = clock_type::now();
    for (auto& sample : latency)
    {
        const auto before = clock_type::now();
        require(operation());
        sample = std::chrono::duration_cast<std::chrono::nanoseconds>(clock_type::now() - before);
    }
    report(label, latency, clock_type::now() - start);
}

template<std::size_t Depth>
void queue_transfer(const char* label)
{
    struct message
    {
        clock_type::time_point sent;
        std::size_t            sequence;
    };
    microsal::queue<message, Depth> queue;
    require(queue.valid());
    samples                      latency(count);
    clock_type::time_point       start;
    std::barrier                 ready(2, [&]() noexcept { start = clock_type::now(); });
    constexpr microsal::milliseconds timeout{2000};
    std::thread                  producer(
        [&]
        {
            ready.arrive_and_wait();
            for (std::size_t i = 0; i < count; ++i)
            {
                require(queue.send_for({clock_type::now(), i}, timeout));
            }
        });
    ready.arrive_and_wait();
    for (std::size_t i = 0; i < count; ++i)
    {
        message item{};
        require(queue.receive_for(item, timeout));
        latency[i] = std::chrono::duration_cast<std::chrono::nanoseconds>(clock_type::now() - item.sent);
        require(item.sequence == i);
    }
    const auto elapsed = clock_type::now() - start;
    producer.join();
    require(queue.empty());
    report(label, latency, elapsed);
}
}  // namespace

int main()
{
    for (auto workers : {1, 2, 4, 8})
    {
        char label[64];
        std::snprintf(label, sizeof(label), "Mutex acquisition (%d threads)", workers);
        mutex_contention(workers, label);
    }
    microsal::semaphore   sem{microsal::semaphore_type::binary, 0U};
    microsal::event_flags flags;
    measure("Semaphore give/take",
            [&] { return sem.checked_give().ok() && sem.checked_take(microsal::milliseconds{0}).ok(); });
    measure("Event set/wait",
            [&] { return flags.set(1U).ok() && flags.wait_any(1U, nullptr, true, microsal::milliseconds{0}).ok(); });
    queue_transfer<1>("Queue depth 1");
    queue_transfer<64>("Queue depth 64");
}
