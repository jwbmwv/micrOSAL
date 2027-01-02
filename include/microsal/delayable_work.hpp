// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file delayable_work.hpp
/// @brief OSAL delayable work item built on timer + work_queue
/// @details Provides microsal::delayable_work, a portable helper for scheduling a
///          work_queue callback to run after a delay in thread context.
///
///          The implementation is intentionally conservative:
///          - only one delayed submission may be armed at a time
///          - once the timer has handed the callback to the work queue,
///            cancel/reschedule return would_block until the callback runs
///          - close() reclaims the timer and waits for queued/running work
///          - destruction performs close() and aborts if cleanup remains unsafe
///
///          This keeps the primitive allocation-free and avoids backend-
///          specific delayed-work contracts.
/// @ingroup osal_delayable_work
#pragma once

#ifndef MICROSAL_DELAYABLE_WORK_HPP
#define MICROSAL_DELAYABLE_WORK_HPP

#include <microutil/counter.hpp>
#include "error.hpp"
#include "detail/failure_policy.hpp"
#include "mutex.hpp"
#include "thread.hpp"
#include "timer.hpp"
#include "types.hpp"
#include "work_queue.hpp"

#include "detail/atomic_compat.hpp"
#include <cstddef>
#include <cstdint>

namespace microsal
{

namespace detail
{

template<bool Supported>
class delayable_work_timer_storage;

template<>
class delayable_work_timer_storage<true>
{
public:
    delayable_work_timer_storage(osal_timer_callback_t callback, void* arg, milliseconds period, timer_mode mode,
                                 const char* name) noexcept
        : timer_(callback, arg, period, mode, name)
    {
    }

    [[nodiscard]] bool   valid() const noexcept { return timer_.valid(); }
    [[nodiscard]] result close() noexcept { return timer_.close(); }
    [[nodiscard]] result start() noexcept { return timer_.start(); }
    [[nodiscard]] result stop() noexcept { return timer_.stop(); }
    [[nodiscard]] result set_period(milliseconds period) noexcept { return timer_.set_period(period); }

private:
    timer timer_;
};

template<>
class delayable_work_timer_storage<false>
{
public:
    delayable_work_timer_storage(osal_timer_callback_t, void*, milliseconds, timer_mode, const char*) noexcept {}

    [[nodiscard]] bool   valid() const noexcept { return false; }
    [[nodiscard]] result close() noexcept { return error_code::not_supported; }
    [[nodiscard]] result start() noexcept { return error_code::not_supported; }
    [[nodiscard]] result stop() noexcept { return error_code::not_supported; }
    [[nodiscard]] result set_period(milliseconds) noexcept { return error_code::not_supported; }
};

}  // namespace detail

/// @defgroup osal_delayable_work OSAL Delayable Work
/// @brief Delayed submission of work_queue callbacks.
/// @{

/// @brief Delayable submission of a single callback onto a work queue.
/// @details This helper owns a one-shot timer that enqueues the bound callback
///          onto a target work queue once the delay expires. The callback
///          always executes in work-queue thread context, even on backends
///          where timer callbacks may run from ISR context.
///          Backends that cannot reclaim timers after start do not support this
///          helper; construction leaves it invalid without creating a timer.
///
///          The type is intentionally non-copyable and supports at most one
///          armed delay at a time.
///
/// @warning **Polling cost:** The `flush()` method uses busy-polling with
///          `thread::sleep_for()` to wait for the item to become idle.  This
///          is safe on all backends (including ISR-timer backends that cannot
///          signal a condition variable) but consumes CPU while waiting.
///          Prefer short timeouts or infrequent calls to `flush()`.
class delayable_work
{
public:
    /// @brief True when the active backend can safely support delayable work.
    static constexpr bool is_supported = supports_requirement<support_requirement::delayable_work>;

    /// @brief Enforce delayable-work support at compile time.
    template<typename Backend = active_backend>
    static consteval void require_support()
    {
        require_backend_support<support_requirement::delayable_work, Backend>();
    }

    /// @brief Construct a delayable work item.
    /// @param[in] queue Target work queue used to execute the callback.
    /// @param[in] func  Callback invoked when the delay expires.
    /// @param[in] arg   Opaque pointer passed back to @p func.
    /// @param[in] name  Optional debug name for the backing timer.
    /// @details The queue, callback, and argument must remain valid until all
    ///          submitted work completes and the item is closed. Check valid()
    ///          before scheduling. Timer expiration hands work to the queue;
    ///          the callback itself runs in worker-thread context. When
    ///          is_supported is false, this object remains invalid.
    delayable_work(work_queue& queue, work_func_t func, void* arg = nullptr, const char* name = "dw") noexcept
        : queue_(&queue), func_(func), arg_(arg),
          timer_{timer_thunk, this, milliseconds{1}, timer_mode::one_shot, name},
          state_(static_cast<std::uint32_t>(state::idle)), dispatch_error_(static_cast<std::int32_t>(error_code::ok)),
          dispatch_failed_(false), valid_(queue.valid() && (func != nullptr) && mtx_.valid() && timer_.valid() &&
                                          delayable_work_backend<active_backend>)
    {
    }

    /// @brief Closes the item before member storage is destroyed.
    /// @details If close cannot safely reclaim the timer or outstanding work,
    ///          destruction aborts rather than leave a callback referencing
    ///          destroyed storage. See close() for recovery requirements.
    ~delayable_work() noexcept
    {
        const result closed = close(milliseconds{-1});
        if (!closed.ok() && (timer_.valid() || pending()))
        {
            detail::fatal("microsal::delayable_work destructor could not safely close its timer");
        }
    }

    /// @brief Copy construction is disabled; timer and callback state are uniquely owned.
    delayable_work(const delayable_work&) = delete;
    /// @brief Copy assignment is disabled; timer and callback state are uniquely owned.
    delayable_work& operator=(const delayable_work&) = delete;
    /// @brief Move construction is disabled because queued callbacks retain this object's address.
    delayable_work(delayable_work&&) = delete;
    /// @brief Move assignment is disabled because queued callbacks retain this object's address.
    delayable_work& operator=(delayable_work&&) = delete;

    /// @brief Arm the work item to run after @p delay.
    /// @param[in] delay Delay before the callback is submitted to the queue.
    ///                  Zero or negative delays enqueue immediately.
    /// @retval error_code::ok              The callback was scheduled successfully.
    /// @retval error_code::not_initialized The helper was not initialized successfully.
    /// @retval error_code::already_exists  A delay or queued callback is already pending.
    /// @retval error_code::would_block     The timer/work queue cannot accept the submission now.
    /// @par Propagated errors
    /// Errors from the backing timer or work queue are propagated unchanged.
    result schedule(milliseconds delay) noexcept
    {
        if (!valid_)
        {
            return error_code::not_initialized;
        }

        mutex::lock_guard lock{mtx_};
        if (load_state() != state::idle)
        {
            return error_code::already_exists;
        }

        clear_dispatch_error_locked();
        return (delay.count() <= 0) ? enqueue_locked() : arm_locked(delay);
    }

    /// @brief Replace any currently armed delay with a new one.
    /// @param[in] delay New delay before queue submission.
    /// @retval error_code::ok              The callback was rescheduled successfully.
    /// @retval error_code::not_initialized The helper was not initialized successfully.
    /// @retval error_code::would_block     The callback is queued or already executing.
    /// @par Propagated errors
    /// Errors from the backing timer or work queue are propagated unchanged.
    result reschedule(milliseconds delay) noexcept
    {
        if (!valid_)
        {
            return error_code::not_initialized;
        }

        mutex::lock_guard lock{mtx_};
        state             current = load_state();
        if ((current == state::queued) || (current == state::running) || (current == state::stopping))
        {
            return error_code::would_block;
        }

        if (current == state::armed)
        {
            state expected = state::armed;
            if (!compare_exchange_state(expected, state::stopping))
            {
                return error_code::would_block;
            }
            const result stopped = timer_.stop();
            if (!stopped.ok())
            {
                store_state(state::armed);
                return stopped;
            }
            store_state(state::idle);
        }

        clear_dispatch_error_locked();
        return (delay.count() <= 0) ? enqueue_locked() : arm_locked(delay);
    }

    /// @brief Cancel an armed delay before it reaches the work queue.
    /// @retval error_code::ok              The item was idle or its timer was stopped.
    /// @retval error_code::not_initialized The helper was not initialized successfully.
    /// @retval error_code::would_block     The callback is queued or already running.
    /// @par Propagated errors
    /// Errors from stopping the backing timer are propagated unchanged.
    result cancel() noexcept
    {
        if (!valid_)
        {
            return error_code::not_initialized;
        }

        mutex::lock_guard lock{mtx_};
        if (load_state() == state::idle)
        {
            clear_dispatch_error_locked();
            return ok();
        }

        state expected = state::armed;
        if (!compare_exchange_state(expected, state::stopping))
        {
            return (expected == state::idle) ? ok() : result{error_code::would_block};
        }

        const result stopped = timer_.stop();
        store_state(stopped.ok() ? state::idle : state::armed);
        if (stopped.ok())
        {
            clear_dispatch_error_locked();
        }
        return stopped;
    }

    /// @brief Wait until the item becomes idle.
    /// @param[in] timeout Maximum time to wait. A negative value waits forever.
    /// @retval error_code::ok              The item became idle.
    /// @retval error_code::not_initialized The helper was not initialized successfully.
    /// @retval error_code::timeout         The deadline expired before the item became idle.
    /// @par Deferred errors
    /// A submission error captured when the timer tried to queue the callback is returned unchanged.
    /// @details This operation polls at the platform tick interval so it
    ///          remains safe on backends where timer callbacks run in ISR
    ///          context and cannot signal a condition variable directly.
    result flush(milliseconds timeout = milliseconds{5000}) noexcept
    {
        if (!valid_)
        {
            return error_code::not_initialized;
        }

        const monotonic_deadline flush_deadline = monotonic_deadline::after(timeout);
        while (load_state() != state::idle)
        {
            if ((timeout.count() >= 0) && flush_deadline.expired())
            {
                return error_code::timeout;
            }
            thread::sleep_for(poll_interval());
        }

        return consume_dispatch_error();
    }

    /// @brief Reclaim the timer, cancel its arm, and drain this item's queued/running callback.
    /// @details Thread context only. Quiesce other public operations first and keep
    ///          the queue alive and draining; never call from its worker or cancel
    ///          the queued thunk externally. A timer-close failure retains ownership.
    ///          Once the timer closes, valid() is false even if draining times out;
    ///          retain this object and its argument and retry close() on failure.
    ///          Backends without timer reclamation after start return not_supported;
    ///          use application-lifetime storage there. Idempotent after success.
    /// @param[in] timeout Maximum drain wait; negative waits forever. Does not bound
    ///                    the backend's synchronous timer destruction.
    /// @par Other errors
    /// Timer and deferred-dispatch errors are returned unchanged; consult the backend result.
    /// @return Timer-close errors, timeout, or a deferred dispatch error, otherwise ok.
    ///         A deferred dispatch error is reported only after safe reclamation;
    ///         it does not make destruction fatal.
    [[nodiscard]] result close(milliseconds timeout = milliseconds{5000}) noexcept
    {
        const auto   deadline = monotonic_deadline::after(timeout);
        const result closed   = timer_.close();
        if (!closed.ok())
        {
            return closed;
        }
        valid_ = false;

        // Successful timer reclamation is the barrier against late timer thunks.
        state expected = state::armed;
        (void)compare_exchange_state(expected, state::idle);
        while (load_state() != state::idle)
        {
            if (timeout.count() >= 0 && deadline.expired())
            {
                return error_code::timeout;
            }
            thread::sleep_for(poll_interval());
        }
        return consume_dispatch_error();
    }

    /// @brief Report whether the helper initialized successfully.
    /// @return `true` when the mutex, timer, and callback binding are usable.
    [[nodiscard]] bool valid() const noexcept { return valid_; }

    /// @brief Report whether the work item is currently armed in the timer.
    /// @return `true` when waiting for timer expiry and not yet queued.
    [[nodiscard]] bool scheduled() const noexcept { return load_state() == state::armed; }

    /// @brief Report whether any work is still outstanding.
    /// @return `true` when the item is armed, queued, or running.
    [[nodiscard]] bool pending() const noexcept
    {
        const state current = load_state();
        return current != state::idle;
    }

    /// @brief Report whether the callback is executing on the work queue.
    /// @return `true` when the work callback is currently running.
    [[nodiscard]] bool running() const noexcept { return load_state() == state::running; }

private:
    enum class state : std::uint8_t
    {
        idle     = 0U,
        armed    = 1U,
        queued   = 2U,
        running  = 3U,
        stopping = 4U,
    };

    static void timer_thunk(void* arg) noexcept
    {
        auto* self = static_cast<delayable_work*>(arg);
        if (self != nullptr)
        {
            self->on_timer();
        }
    }

    static void work_thunk(void* arg) noexcept
    {
        auto* self = static_cast<delayable_work*>(arg);
        if (self != nullptr)
        {
            self->run_work();
        }
    }

    void on_timer() noexcept
    {
        auto expected = state_.load(std::memory_order_acquire);
        if (decode_state(expected) != state::armed)
        {
            return;
        }
        const auto started = load_time(start_low_, start_high_);
        const auto delay   = load_time(delay_low_, delay_high_);
        const auto now     = static_cast<std::uint64_t>(osal_clock_monotonic_ms());
        if (!microutil::has_elapsed(now, started, delay))
        {
            return;
        }
        if (!state_.compare_exchange_strong(expected, with_state(expected, state::queued), std::memory_order_acq_rel,
                                            std::memory_order_acquire))
        {
            return;
        }

        const result r = active_capabilities::timer_callbacks_may_run_in_isr ? queue_->submit_from_isr(work_thunk, this)
                                                                             : queue_->submit(work_thunk, this);
        if (!r.ok())
        {
            set_dispatch_error(r.code());
            store_state(state::idle);
        }
    }

    void run_work() noexcept
    {
        state expected = state::queued;
        if (!compare_exchange_state(expected, state::running))
        {
            return;
        }

        func_(arg_);

        expected = state::running;
        (void)compare_exchange_state(expected, state::idle);
    }

    result arm_locked(milliseconds delay) noexcept
    {
        const auto   now        = static_cast<std::uint64_t>(osal_clock_monotonic_ms());
        const result set_period = timer_.set_period(delay);
        if (!set_period.ok())
        {
            return set_period;
        }

        store_time(start_low_, start_high_, now);
        store_time(delay_low_, delay_high_, static_cast<std::uint64_t>(delay.count()));
        const auto generation = (state_.load(std::memory_order_relaxed) & ~kStateMask) + kGenerationStep;
        state_.store(generation | static_cast<std::uint32_t>(state::armed), std::memory_order_release);
        const result start = timer_.start();
        if (!start.ok())
        {
            store_state(state::idle);
            return start;
        }
        return ok();
    }

    result enqueue_locked() noexcept
    {
        store_state(state::queued);
        const result r = queue_->submit(work_thunk, this);
        if (r.ok())
        {
            return ok();
        }

        set_dispatch_error(r.code());
        store_state(state::idle);
        return r;
    }

    void clear_dispatch_error_locked() noexcept
    {
        dispatch_error_.store(static_cast<std::int32_t>(error_code::ok), std::memory_order_release);
        dispatch_failed_.store(false, std::memory_order_release);
    }

    void set_dispatch_error(error_code code) noexcept
    {
        dispatch_error_.store(static_cast<std::int32_t>(code), std::memory_order_release);
        dispatch_failed_.store(true, std::memory_order_release);
    }

    [[nodiscard]] result consume_dispatch_error() noexcept
    {
        if (!dispatch_failed_.exchange(false, std::memory_order_acq_rel))
        {
            return ok();
        }

        const auto code = static_cast<error_code>(
            dispatch_error_.exchange(static_cast<std::int32_t>(error_code::ok), std::memory_order_acq_rel));
        return result{code};
    }

    [[nodiscard]] state load_state() const noexcept { return decode_state(state_.load(std::memory_order_acquire)); }

    void store_state(state value) noexcept
    {
        const auto current = state_.load(std::memory_order_relaxed);
        state_.store(with_state(current, value), std::memory_order_release);
    }

    bool compare_exchange_state(state& expected, state desired) noexcept
    {
        auto expected_raw = state_.load(std::memory_order_acquire);
        if (decode_state(expected_raw) != expected)
        {
            expected = decode_state(expected_raw);
            return false;
        }
        const bool exchanged = state_.compare_exchange_strong(expected_raw, with_state(expected_raw, desired),
                                                              std::memory_order_acq_rel, std::memory_order_acquire);
        expected             = decode_state(expected_raw);
        return exchanged;
    }

    static constexpr std::uint32_t kStateMask      = 7U;
    static constexpr std::uint32_t kGenerationStep = 8U;

    static state decode_state(std::uint32_t value) noexcept { return static_cast<state>(value & kStateMask); }

    static std::uint32_t with_state(std::uint32_t value, state desired) noexcept
    {
        return (value & ~kStateMask) | static_cast<std::uint32_t>(desired);
    }

    // Split timestamps keep timer-ISR accesses on lock-free 32-bit atomics.
    static std::uint64_t load_time(const std::atomic<std::uint32_t>& low,
                                   const std::atomic<std::uint32_t>& high) noexcept
    {
        return (static_cast<std::uint64_t>(high.load(std::memory_order_relaxed)) << 32U) |
               low.load(std::memory_order_relaxed);
    }

    static void store_time(std::atomic<std::uint32_t>& low, std::atomic<std::uint32_t>& high,
                           std::uint64_t value) noexcept
    {
        low.store(static_cast<std::uint32_t>(value), std::memory_order_relaxed);
        high.store(static_cast<std::uint32_t>(value >> 32U), std::memory_order_relaxed);
    }

    [[nodiscard]] static milliseconds poll_interval() noexcept
    {
        const auto tick = clock_utils::ticks_to_ms(static_cast<tick_t>(1));
        return (tick.count() > 0) ? tick : milliseconds{1};
    }

    work_queue*                                                                  queue_;
    work_func_t                                                                  func_;
    void*                                                                        arg_;
    mutable mutex                                                                mtx_;
    detail::delayable_work_timer_storage<delayable_work_backend<active_backend>> timer_;
    std::atomic<std::uint32_t>                                                   state_;
    std::atomic<std::uint32_t>                                                   start_low_{0U};
    std::atomic<std::uint32_t>                                                   start_high_{0U};
    std::atomic<std::uint32_t>                                                   delay_low_{0U};
    std::atomic<std::uint32_t>                                                   delay_high_{0U};
    std::atomic<std::int32_t>                                                    dispatch_error_;
    std::atomic<bool>                                                            dispatch_failed_;
    bool                                                                         valid_{false};
};

/// @} // osal_delayable_work

}  // namespace microsal

#endif  // MICROSAL_DELAYABLE_WORK_HPP
