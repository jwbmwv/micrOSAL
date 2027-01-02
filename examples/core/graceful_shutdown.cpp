// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

#include <microsal/semaphore.hpp>
#include <microsal/stop_token.hpp>
#include <microsal/thread.hpp>

#include <cstdio>
#include <cstdlib>

namespace
{

struct worker_state
{
    microsal::stop_token token{};
    microsal::semaphore* wake{};
    bool                 stopped{};
    microsal::result     callback_status{};
    microsal::result     worker_status{};
};

void wake_worker(void* argument) noexcept
{
    auto& state           = *static_cast<worker_state*>(argument);
    state.callback_status = state.wake->checked_give();
}

void run_worker(void* argument)
{
    auto&                  state = *static_cast<worker_state*>(argument);
    const microsal::result wait  = state.wake->checked_take();
    state.worker_status          = wait;
    state.stopped                = wait.ok() && state.token.stop_requested();
}

}  // namespace

int main()
{
    microsal::stop_source source;
    microsal::semaphore   wake{microsal::semaphore_type::binary, 0U};
    if (!source.valid() || !wake.valid())
    {
        std::fputs("failed to initialize shutdown primitives\n", stderr);
        return 1;
    }

    worker_state            state{source.get_token(), &wake};
    microsal::stop_callback callback{state.token, wake_worker, &state};
    if (!callback.status().ok())
    {
        std::fputs("failed to register shutdown callback\n", stderr);
        return 1;
    }

    microsal::thread              worker;
    const microsal::thread_config config{
        .entry = run_worker,
        .arg   = &state,
        .name  = "worker",
    };
    if (!worker.create(config).ok())
    {
        std::fputs("failed to start worker\n", stderr);
        return 1;
    }

    bool                   first_request = false;
    const microsal::result requested     = source.request_stop(first_request);
    if (!requested.ok())
    {
        const microsal::result woke = wake.checked_give();
        if (!woke.ok())
        {
            std::fputs("failed to wake worker after stop request error\n", stderr);
            std::abort();
        }
    }
    const microsal::result joined = worker.join();
    if (!joined.ok())
    {
        std::abort();
    }
    const microsal::result closed = callback.close();
    if (!requested.ok() || !first_request || !closed.ok() || !state.callback_status.ok() || !state.worker_status.ok() ||
        !state.stopped)
    {
        std::fputs("worker shutdown did not complete cleanly\n", stderr);
        return 1;
    }

    std::puts("stop request woke the worker; worker exited and joined");
    return 0;
}
