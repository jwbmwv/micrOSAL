#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 James Baldwin
# SPDX-License-Identifier: Apache-2.0

# Measure object layouts without running a target executable. Use the matching nm.
set -euo pipefail
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
for backend in linux posix bare_metal cortex_m4; do
    compiler=${CXX:-c++}
    symbols=${NM:-nm}
    flags=()
    profile=$backend
    if [[ $backend == cortex_m4 ]]; then
        backend=bare_metal
        compiler=arm-none-eabi-g++
        symbols=arm-none-eabi-nm
        flags=(-mcpu=cortex-m4 -mthumb)
    fi
    tag=${backend^^}
    bits=64
    if [[ $backend == bare_metal ]]; then
        tag=BAREMETAL
        bits=32
    fi
    {
        echo "#include \"src/$backend/${backend}_backend.cpp\""
        cat <<'CPP'
#include <microsal/microsal.hpp>
#define MEASURE(name, ...) unsigned char ram_##name[sizeof(__VA_ARGS__)]
MEASURE(mutex, microsal::mutex);
MEASURE(semaphore, microsal::semaphore);
MEASURE(queue, microsal::queue<std::uint32_t, 16>);
MEASURE(timer, microsal::timer);
MEASURE(thread, microsal::thread);
MEASURE(work_queue, microsal::work_queue);
CPP
        if [[ $backend == bare_metal ]]; then
            for pool in bm_tasks bm_mutex_pool bm_sem_pool bm_queue_pool bm_timer_pool emu_mpool_pool emu_wq_pool; do
                echo "MEASURE($pool, $pool);"
            done
        else
            echo "MEASURE(queue_control, ${backend}_queue_obj);"
            echo "MEASURE(timer_control, ${backend}_timer_ctx);"
            echo "MEASURE(thread_context, ${backend}_thread_ctx);"
            echo 'MEASURE(thread_id, pthread_t);'
            echo "MEASURE(work_control, posix_wq_obj);"
            echo "MEASURE(work_item, microsal::work_item);"
            echo 'MEASURE(mutex_control, pthread_mutex_t);'
            echo 'MEASURE(semaphore_control, posix_bounded_semaphore);'
        fi
    } > "$tmp/probe.cpp"
    "$compiler" "${flags[@]}" -std=c++20 -O2 -fno-exceptions -fno-rtti -I. -Iinclude \
        -DOSAL_BACKEND_"$tag" -DOSAL_CFG_NATIVE_TICK_BITS="$bits" \
        -DOSAL_CFG_DIAGNOSTICS=0 -DOSAL_CFG_TICK_TYPE_U32 -c "$tmp/probe.cpp" -o "$tmp/probe.o"
    echo "$profile (bytes)"
    "$symbols" -S -t d "$tmp/probe.o" | awk '$4 ~ /^ram_/ {print substr($4,5), $2+0}'
done
