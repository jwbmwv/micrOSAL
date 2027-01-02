// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

#include <microsal/mutex.hpp>
#include <microsal/queue.hpp>
#include <microsal/semaphore.hpp>
#include <microsal/version.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <semaphore>

namespace
{

constexpr std::uint32_t iterations   = 200'000U;
constexpr std::size_t   sample_count = 7U;
std::uint64_t           checksum_sink{};

template<typename Operation>
double median_nanoseconds_per_pair(Operation operation)
{
    std::array<double, sample_count> samples{};
    for (double& sample : samples)
    {
        const auto start = std::chrono::steady_clock::now();
        checksum_sink += operation();
        const auto elapsed = std::chrono::steady_clock::now() - start;
        sample             = std::chrono::duration<double, std::nano>{elapsed}.count() / iterations;
    }
    for (std::size_t i = 1U; i < samples.size(); ++i)
    {
        const double current = samples[i];
        std::size_t  j       = i;
        while (j > 0U && samples[j - 1U] > current)
        {
            samples[j] = samples[j - 1U];
            --j;
        }
        samples[j] = current;
    }
    return samples[samples.size() / 2U];
}

template<typename Operation>
void report(const char* label, Operation operation)
{
    const double median = median_nanoseconds_per_pair(operation);
    std::cout << std::left << std::setw(28) << label << std::right << std::fixed << std::setprecision(2) << median
              << " ns/pair (median of " << sample_count << " x " << iterations << ")\n";
}

}  // namespace

int main()
{
    std::cout << "MicrOSAL " << microsal::version().major << '.' << microsal::version().minor << '.' << microsal::version().patch
              << " | compiler: " << __VERSION__ << " | C++" << __cplusplus << " | tick=" << sizeof(microsal::tick_t) * 8U
              << " bits | diagnostics=" << (microsal::diagnostics_enabled ? "on" : "off") << '\n'
              << "Single-threaded hosted measurements; compare only matching machine/build settings.\n";

    microsal::mutex osal_mutex;
    bool        osal_mutex_ok = osal_mutex.valid();
    if (!osal_mutex_ok)
    {
        std::cerr << "OSAL mutex benchmark failed\n";
        return 1;
    }
    report("microsal::mutex lock/unlock",
           [&osal_mutex, &osal_mutex_ok]() -> std::uint64_t
           {
               for (std::uint32_t i = 0U; i < iterations; ++i)
               {
                   if (!osal_mutex.checked_lock().ok() || !osal_mutex.checked_unlock().ok())
                   {
                       osal_mutex_ok = false;
                       return 0U;
                   }
               }
               return iterations;
           });
    if (!osal_mutex_ok)
    {
        std::cerr << "OSAL mutex benchmark failed\n";
        return 1;
    }

    std::mutex native_mutex;
    report("std::mutex lock/unlock",
           [&native_mutex]() -> std::uint64_t
           {
               for (std::uint32_t i = 0U; i < iterations; ++i)
               {
                   std::lock_guard lock{native_mutex};
               }
               return iterations;
           });

    microsal::semaphore osal_semaphore{microsal::semaphore_type::binary, 0U};
    bool            osal_semaphore_ok = osal_semaphore.valid();
    if (!osal_semaphore_ok)
    {
        std::cerr << "OSAL semaphore benchmark failed\n";
        return 1;
    }
    report("osal binary semaphore",
           [&osal_semaphore, &osal_semaphore_ok]() -> std::uint64_t
           {
               for (std::uint32_t i = 0U; i < iterations; ++i)
               {
                   if (!osal_semaphore.checked_give().ok() || !osal_semaphore.checked_take().ok())
                   {
                       osal_semaphore_ok = false;
                       return 0U;
                   }
               }
               return iterations;
           });
    if (!osal_semaphore_ok)
    {
        std::cerr << "OSAL semaphore benchmark failed\n";
        return 1;
    }

    std::binary_semaphore native_semaphore{0};
    report("std::binary_semaphore",
           [&native_semaphore]() -> std::uint64_t
           {
               for (std::uint32_t i = 0U; i < iterations; ++i)
               {
                   native_semaphore.release();
                   native_semaphore.acquire();
               }
               return iterations;
           });

    microsal::queue<std::uint32_t, 1U> osal_queue;
    bool                           osal_queue_ok = osal_queue.valid();
    if (!osal_queue_ok)
    {
        std::cerr << "OSAL queue benchmark failed\n";
        return 1;
    }
    report("osal queue send/receive",
           [&osal_queue, &osal_queue_ok]() -> std::uint64_t
           {
               std::uint64_t checksum{};
               for (std::uint32_t i = 0U; i < iterations; ++i)
               {
                   std::uint32_t value{};
                   if (!osal_queue.try_send(i) || !osal_queue.try_receive(value))
                   {
                       osal_queue_ok = false;
                       return 0U;
                   }
                   checksum += value;
               }
               return checksum;
           });
    if (!osal_queue_ok)
    {
        std::cerr << "OSAL queue benchmark failed\n";
        return 1;
    }

    std::deque<std::uint32_t> native_queue;
    report("std::deque push/pop",
           [&native_queue]() -> std::uint64_t
           {
               std::uint64_t checksum{};
               for (std::uint32_t i = 0U; i < iterations; ++i)
               {
                   native_queue.push_back(i);
                   checksum += native_queue.front();
                   native_queue.pop_front();
               }
               return checksum;
           });

    std::cout << "checksum=" << checksum_sink << '\n';
    return 0;
}
