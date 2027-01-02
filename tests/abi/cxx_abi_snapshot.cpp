// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

#include <microsal/event_flags.hpp>
#include <microsal/memory_pool.hpp>
#include <microsal/mutex.hpp>
#include <microsal/notification.hpp>
#include <microsal/queue.hpp>
#include <microsal/semaphore.hpp>
#include <microsal/stop_token.hpp>
#include <microsal/thread.hpp>
#include <microsal/timer.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>

#define TYPE(...) std::printf("type " #__VA_ARGS__ " size=%zu align=%zu\n", sizeof(__VA_ARGS__), alignof(__VA_ARGS__))

int main()
{
    TYPE(microsal::error_code);
    TYPE(microsal::result);
    TYPE(microsal::tick_t);
    TYPE(microsal::mutex);
    TYPE(microsal::semaphore);
    TYPE(microsal::queue<std::uint32_t, 8U>);
    TYPE(microsal::thread);
    TYPE(microsal::timer);
    TYPE(microsal::event_flags);
    TYPE(microsal::memory_pool);
    TYPE(microsal::notification<4U>);
    TYPE(microsal::stop_token);
    TYPE(microsal::stop_source);
    TYPE(microsal::stop_callback);
    return 0;
}

#undef TYPE
