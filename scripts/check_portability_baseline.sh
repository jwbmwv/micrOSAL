#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 James Baldwin
# SPDX-License-Identifier: Apache-2.0

# Validates embedded diagnostics and timeout-conversion portability baselines.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ARM_CXX="${ARM_CXX:-arm-none-eabi-g++}"
ARM_NM="${ARM_NM:-arm-none-eabi-nm}"
ARM_SIZE="${ARM_SIZE:-arm-none-eabi-size}"
CLANGXX="${CLANGXX:-clang++}"
TMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TMP_DIR"' EXIT

for tool in "$ARM_CXX" "$ARM_NM" "$ARM_SIZE" "$CLANGXX"; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "ERROR: required tool not found: $tool" >&2
        exit 1
    fi
done

cat >"$TMP_DIR/queue_link.cpp" <<'EOF'
#include <microsal/queue.hpp>

extern "C"
{
microsal::result osal_queue_create(microsal::active_traits::queue_handle_t*, void*, std::size_t, std::size_t) noexcept
{
    return {};
}
microsal::result osal_queue_destroy(microsal::active_traits::queue_handle_t*) noexcept
{
    return {};
}
microsal::result osal_queue_send(microsal::active_traits::queue_handle_t*, const void*, microsal::tick_t) noexcept
{
    return {};
}
std::size_t osal_queue_count(const microsal::active_traits::queue_handle_t*) noexcept
{
    return 0U;
}
}

microsal::queue<std::uint32_t, 4U> queue;

int main()
{
    return queue.try_send(1U) ? 0 : 1;
}
EOF

COMMON_FLAGS=(
    -mthumb
    -std=c++20
    -Os
    -fno-exceptions
    -fno-rtti
    -DOSAL_BACKEND_BAREMETAL
    "-I$ROOT/include"
)

"$ARM_CXX" -mcpu=cortex-m4 "${COMMON_FLAGS[@]}" -ffunction-sections -fdata-sections \
    -c "$TMP_DIR/queue_link.cpp" \
    -o "$TMP_DIR/queue_m4.o"
"$ARM_CXX" -mcpu=cortex-m4 "${COMMON_FLAGS[@]}" -ffunction-sections -fdata-sections \
    -c "$ROOT/src/common/abi_guard.cpp" \
    -o "$TMP_DIR/abi_guard_m4.o"
"$ARM_CXX" -mcpu=cortex-m4 -mthumb "$TMP_DIR/queue_m4.o" "$TMP_DIR/abi_guard_m4.o" --specs=nosys.specs \
    -Wl,--gc-sections -o "$TMP_DIR/queue_m4.elf" \
    >"$TMP_DIR/m4.log" 2>&1 || {
    cat "$TMP_DIR/m4.log" >&2
    echo "ERROR: baseline Cortex-M4 queue link unexpectedly failed." >&2
    exit 1
}
echo "Cortex-M4 baseline: queue link succeeds."
echo "Cortex-M4 queue probe object size (bytes):"
"$ARM_SIZE" "$TMP_DIR/queue_m4.o"

if ! "$ARM_CXX" -mcpu=cortex-m0plus "${COMMON_FLAGS[@]}" -DOSAL_CFG_DIAGNOSTICS=0 \
    "$TMP_DIR/queue_link.cpp" "$ROOT/src/common/abi_guard.cpp" \
    --specs=nosys.specs -o "$TMP_DIR/queue_m0.elf" >"$TMP_DIR/m0.log" 2>&1; then
    cat "$TMP_DIR/m0.log" >&2
    echo "ERROR: Cortex-M0+ diagnostics-off queue link failed." >&2
    exit 1
fi
echo "Cortex-M0+ diagnostics-off baseline: queue link succeeds without lock-free atomics."

if "$ARM_CXX" -mcpu=cortex-m0plus "${COMMON_FLAGS[@]}" -DOSAL_CFG_DIAGNOSTICS=1 \
    -c "$TMP_DIR/queue_link.cpp" -o "$TMP_DIR/queue_m0_on.o" >"$TMP_DIR/m0_on.log" 2>&1; then
    echo "ERROR: Cortex-M0+ accepted diagnostics-on despite non-lock-free uint32 atomics." >&2
    exit 1
fi
if ! grep -Fq "Diagnostics require lock-free uint32 atomics" "$TMP_DIR/m0_on.log"; then
    cat "$TMP_DIR/m0_on.log" >&2
    echo "ERROR: Cortex-M0+ diagnostics-on failed for an unexpected reason." >&2
    exit 1
fi
echo "Cortex-M0+ diagnostics-on baseline: compile-time rejection confirmed."

cat >"$TMP_DIR/timed_wait.cpp" <<'EOF'
#include <microsal/semaphore.hpp>

bool timed_wait(microsal::semaphore& sem) noexcept
{
    return sem.take_for(std::chrono::milliseconds{7});
}
EOF
"$ARM_CXX" -mcpu=cortex-m4 "${COMMON_FLAGS[@]}" -c "$TMP_DIR/timed_wait.cpp" \
    -o "$TMP_DIR/timed_wait.o"
undefined_symbols="$("$ARM_NM" -u "$TMP_DIR/timed_wait.o")"
for symbol in __aeabi_ldivmod __aeabi_uldivmod; do
    if grep -Fq "$symbol" <<<"$undefined_symbols"; then
        echo "ERROR: fixed-period timed wait still references division helper $symbol." >&2
        exit 1
    fi
done
echo "Cortex-M4 fixed-period timed wait: no 64-bit division helper references."

cat >"$TMP_DIR/footprint.cpp" <<'EOF'
#include <microsal/mutex.hpp>
#include <microsal/queue.hpp>
#include <microsal/semaphore.hpp>
#include <microsal/timer.hpp>

struct mutex_tag
{
};
struct semaphore_tag
{
};
struct timer_tag
{
};
struct queue_tag
{
};

template<typename Tag, std::size_t Bytes>
__attribute__((used, noinline)) void report_object_size()
{
}

template void report_object_size<mutex_tag, sizeof(microsal::mutex)>();
template void report_object_size<semaphore_tag, sizeof(microsal::semaphore)>();
template void report_object_size<timer_tag, sizeof(microsal::timer)>();
template void report_object_size<queue_tag, sizeof(microsal::queue<std::uint32_t, 1U>)>();
EOF
"$ARM_CXX" -mcpu=cortex-m4 "${COMMON_FLAGS[@]}" -c "$TMP_DIR/footprint.cpp" \
    -o "$TMP_DIR/footprint.o"
echo "Cortex-M4 primitive sizes encoded in report_object_size<Tag, N> symbols:"
"$ARM_NM" -C "$TMP_DIR/footprint.o" | grep 'report_object_size<' | sort -u

# The umbrella header must not pull in SDK headers; only opt-in inline IRQ
# guards (OSAL_CFG_INLINE_IRQ_GUARD=1) may require them.
for backend_header in FreeRTOS.h zephyr/kernel.h; do
    case "$backend_header" in
        FreeRTOS.h) backend=FREERTOS ;;
        zephyr/kernel.h) backend=ZEPHYR ;;
    esac
    if ! printf '#include <microsal/microsal.hpp>\n' |
        "$CLANGXX" -std=c++20 "-DOSAL_BACKEND_$backend" -I"$ROOT/include" \
            -x c++ - -fsyntax-only >"$TMP_DIR/header.log" 2>&1; then
        cat "$TMP_DIR/header.log" >&2
        echo "ERROR: $backend umbrella header requires its SDK; SDK headers must stay isolated in backend sources." >&2
        exit 1
    fi
    echo "$backend baseline: umbrella header compiles without $backend_header."
    if ! printf '#include <microsal/irq_mask_guard.hpp>\n' |
        "$CLANGXX" -std=c++20 "-DOSAL_BACKEND_$backend" -I"$ROOT/include" \
            -x c++ - -fsyntax-only >"$TMP_DIR/irq_guard.log" 2>&1; then
        cat "$TMP_DIR/irq_guard.log" >&2
        echo "ERROR: $backend IRQ guard header requires its SDK by default." >&2
        exit 1
    fi
    if printf '#include <microsal/irq_mask_guard.hpp>\n' |
        "$CLANGXX" -std=c++20 "-DOSAL_BACKEND_$backend" -DOSAL_CFG_INLINE_IRQ_GUARD=1 -I"$ROOT/include" \
            -x c++ - -fsyntax-only >"$TMP_DIR/inline_guard.log" 2>&1; then
        echo "ERROR: $backend inline IRQ guard compiled without its SDK." >&2
        exit 1
    fi
    if ! grep -Fq "$backend_header" "$TMP_DIR/inline_guard.log"; then
        cat "$TMP_DIR/inline_guard.log" >&2
        echo "ERROR: $backend inline IRQ guard failed for an unexpected reason." >&2
        exit 1
    fi
    echo "$backend baseline: inline IRQ guard requires $backend_header."
done
