// SPDX-License-Identifier: Apache-2.0
#include <osal/event_flags.hpp>
#include <osal/memory_pool.hpp>
#include <osal/mutex.hpp>
#include <osal/notification.hpp>
#include <osal/queue.hpp>
#include <osal/semaphore.hpp>
#include <osal/stop_token.hpp>
#include <osal/thread.hpp>
#include <osal/timer.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>

#define TYPE(...) std::printf("type " #__VA_ARGS__ " size=%zu align=%zu\n", sizeof(__VA_ARGS__), alignof(__VA_ARGS__))

int main()
{
    TYPE(osal::error_code);
    TYPE(osal::result);
    TYPE(osal::tick_t);
    TYPE(osal::mutex);
    TYPE(osal::semaphore);
    TYPE(osal::queue<std::uint32_t, 8U>);
    TYPE(osal::thread);
    TYPE(osal::timer);
    TYPE(osal::event_flags);
    TYPE(osal::memory_pool);
    TYPE(osal::notification<4U>);
    TYPE(osal::stop_token);
    TYPE(osal::stop_source);
    TYPE(osal::stop_callback);
    return 0;
}

#undef TYPE
