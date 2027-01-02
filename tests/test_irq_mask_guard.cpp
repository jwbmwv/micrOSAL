// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

/// @file test_irq_mask_guard.cpp
/// @brief Tests for microsal::irq_mask_guard.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#if defined(OSAL_TEST_BAREMETAL_IRQ_HOOKS)
// Only the application sees these hooks; the backend is compiled without them.
namespace test_bsp
{
struct irq_state
{
    bool enabled;
};

bool     interrupts_enabled = true;
unsigned lock_count         = 0U;
unsigned unlock_count       = 0U;

irq_state irq_save() noexcept
{
    const irq_state state{interrupts_enabled};
    interrupts_enabled = false;
    ++lock_count;
    return state;
}

void irq_restore(irq_state state) noexcept
{
    interrupts_enabled = state.enabled;
    ++unlock_count;
}
}  // namespace test_bsp

#define OSAL_BM_IRQ_STATE_T test_bsp::irq_state
#define OSAL_BM_IRQ_LOCK() test_bsp::irq_save()
#define OSAL_BM_IRQ_UNLOCK(state) test_bsp::irq_restore(state)
#endif

#include <microsal/irq_mask_guard.hpp>
#include <microsal/microsal.hpp>

static_assert(microsal::irq_mask_guard::is_supported ==
              microsal::supports_requirement<microsal::support_requirement::irq_mask_guard>);

TEST_CASE("irq_mask_guard: construction reflects support")
{
    microsal::irq_mask_guard guard;

    if constexpr (microsal::irq_mask_guard::is_supported)
    {
        CHECK(guard.active());
    }
    else
    {
        CHECK_FALSE(guard.active());
    }
}

TEST_CASE("irq_mask_guard: nested scopes are safe")
{
    microsal::irq_mask_guard outer;

    if constexpr (microsal::irq_mask_guard::is_supported)
    {
        CHECK(outer.active());
        {
            microsal::irq_mask_guard inner;
            CHECK(inner.active());
            CHECK(outer.active());
        }
        CHECK(outer.active());
    }
    else
    {
        CHECK_FALSE(outer.active());
        {
            microsal::irq_mask_guard inner;
            CHECK_FALSE(inner.active());
        }
    }
}

TEST_CASE("irq_mask_guard: repeated acquire release cycles")
{
    for (int i = 0; i < 5; ++i)
    {
        microsal::irq_mask_guard guard;
        if constexpr (microsal::irq_mask_guard::is_supported)
        {
            CHECK(guard.active());
        }
        else
        {
            CHECK_FALSE(guard.active());
        }
    }
}

#if defined(OSAL_TEST_BAREMETAL_IRQ_HOOKS)
TEST_CASE("irq_mask_guard: application BSP hooks mask and restore nested state")
{
    const bool initial_states[] = {true, false};
    for (const bool initially_enabled : initial_states)
    {
        test_bsp::interrupts_enabled = initially_enabled;
        test_bsp::lock_count         = 0U;
        test_bsp::unlock_count       = 0U;

        {
            microsal::irq_mask_guard outer;
            CHECK_FALSE(test_bsp::interrupts_enabled);
            {
                microsal::irq_mask_guard inner;
                CHECK_FALSE(test_bsp::interrupts_enabled);
            }
            CHECK_FALSE(test_bsp::interrupts_enabled);
        }

        CHECK(test_bsp::interrupts_enabled == initially_enabled);
        CHECK(test_bsp::lock_count == 2U);
        CHECK(test_bsp::unlock_count == 2U);
    }
}
#endif
