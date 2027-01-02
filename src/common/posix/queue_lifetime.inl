// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

// The owner serializes close. Remember partial teardown so retries never
// destroy a condition variable twice.
struct queue_lifetime
{
    enum class stage : unsigned char
    {
        empty,
        mutex,
        first,
        both
    };
    stage live{stage::empty};

    bool release(pthread_mutex_t& mutex, pthread_cond_t& first, pthread_cond_t& second) noexcept
    {
        if (live == stage::both)
        {
            if (pthread_cond_destroy(&second) != 0)
            {
                return false;
            }
            live = stage::first;
        }
        if (live == stage::first)
        {
            if (pthread_cond_destroy(&first) != 0)
            {
                return false;
            }
            live = stage::mutex;
        }
        if (live == stage::mutex && pthread_mutex_destroy(&mutex) != 0)
        {
            return false;
        }
        live = stage::empty;
        return true;
    }

    bool init(pthread_mutex_t& mutex, pthread_cond_t& first, pthread_cond_t& second) noexcept
    {
        if (pthread_mutex_init(&mutex, nullptr) != 0)
        {
            return false;
        }
        live = stage::mutex;
        if (cond_init_monotonic(&first) == 0)
        {
            live = stage::first;
            if (cond_init_monotonic(&second) == 0)
            {
                live = stage::both;
                return true;
            }
        }
        release(mutex, first, second);
        return false;
    }
};
