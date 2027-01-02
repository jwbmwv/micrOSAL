#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 James Baldwin
# SPDX-License-Identifier: Apache-2.0

# Cortex-M4 backend contribution only, excluding CRT, libgcc and application.
set -euo pipefail
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
opt=${OSAL_SIZE_OPT:--Os}
if [[ ${1:-} == --check && "$opt" != -Os ]]; then
    echo "Size budgets require -Os" >&2
    exit 1
fi
arm-none-eabi-g++ -std=c++20 "$opt" -mcpu=cortex-m4 -mthumb -fstack-usage \
    -ffunction-sections -fdata-sections -fno-exceptions -fno-rtti -Iinclude \
    -DOSAL_BACKEND_BAREMETAL -DOSAL_CFG_NATIVE_TICK_BITS=32 \
    -DOSAL_CFG_DIAGNOSTICS=0 -DOSAL_CFG_TICK_TYPE_U32 \
    -c src/bare_metal/bare_metal_backend.cpp -o "$tmp/full.o"
arm-none-eabi-ld -r --gc-sections -u osal_clock_ticks -u osal_mutex_create \
    -u osal_mutex_lock -u osal_mutex_unlock -u osal_mutex_destroy \
    "$tmp/full.o" -o "$tmp/minimal.o"
(cd "$tmp" && arm-none-eabi-size minimal.o full.o)
echo "Largest individual compiler stack estimates (bytes)"
sort -k2,2nr -t $'\t' "$tmp/full.su" | sed -n '1,5p'
# Leave room for compiler-version differences and flag large regressions.
if [[ ${1:-} == --check ]]; then
    # One frame, excluding callees, interrupts and application code.
    awk -F '\t' '$2 > 80 || ($3 ~ /dynamic/ && $3 !~ /bounded/) {print; bad=1}
        END {if (bad || !NR) exit 1}' "$tmp/full.su"
    arm-none-eabi-size "$tmp/minimal.o" "$tmp/full.o" | awk '
        NR == 2 && ($1 + $2 > 512 || $2 + $3 > 128) {bad=1}
        NR == 3 && ($1 + $2 > 10240 || $2 + $3 > 6144) {bad=1}
        END {if (bad || NR != 3) {print "Cortex-M4 backend budget exceeded or missing"; exit 1}}'
fi
