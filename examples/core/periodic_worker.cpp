// SPDX-License-Identifier: Apache-2.0
#include <osal/clock.hpp>
#include <osal/thread.hpp>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace
{

struct worker_state
{
    std::uint32_t completed{};
};

void run_periodic(void* argument)
{
    auto& state    = *static_cast<worker_state*>(argument);
    auto  deadline = osal::monotonic_clock::now() + std::chrono::milliseconds{20};

    for (std::uint32_t iteration = 0U; iteration < 5U; ++iteration)
    {
        osal::thread::sleep_until(deadline);
        ++state.completed;
        deadline += std::chrono::milliseconds{20};
    }
}

}  // namespace

int main()
{
    worker_state              state{};
    osal::thread              worker;
    const osal::thread_config config{
        .entry = run_periodic,
        .arg   = &state,
        .name  = "periodic",
    };

    if (!worker.create(config).ok())
    {
        std::fputs("failed to start periodic worker\n", stderr);
        return 1;
    }
    if (!worker.join().ok())
    {
        std::abort();
    }
    if (state.completed != 5U)
    {
        std::fputs("periodic worker did not complete all iterations\n", stderr);
        return 1;
    }

    std::printf("periodic worker completed %u deadline-based iterations\n", state.completed);
    return 0;
}
