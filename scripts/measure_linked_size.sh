#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 James Baldwin
# SPDX-License-Identifier: Apache-2.0

# Link the same Cortex-M4 workload with section GC alone and with LTO.
set -euo pipefail
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
for profile in gc lto; do
    flags=()
    if [[ $profile == lto ]]; then flags=(-flto); fi
    arm-none-eabi-gcc -std=c++20 -Os -mcpu=cortex-m4 -mthumb -ffunction-sections -fdata-sections \
        -fno-exceptions -fno-rtti -Iinclude -DOSAL_BACKEND_BAREMETAL -DOSAL_CFG_NATIVE_TICK_BITS=32 \
        -DOSAL_CFG_DIAGNOSTICS=0 -DOSAL_CFG_TICK_TYPE_U32 "${flags[@]}" -nostartfiles --specs=nano.specs --specs=nosys.specs \
        -Wl,--gc-sections,-e,microsal_size_entry,-u,osal_baremetal_tick,-Map,"$tmp/$profile.map" \
        benchmarks/embedded_size.cpp src/bare_metal/bare_metal_backend.cpp \
        src/common/abi_guard.cpp src/common/osal_c.cpp -o "$tmp/$profile.elf"
    arm-none-eabi-nm "$tmp/$profile.elf" | grep ' T microsal_size_entry$' >/dev/null
    test -z "$(arm-none-eabi-nm -u "$tmp/$profile.elf")"
done
(cd "$tmp" && arm-none-eabi-size gc.elf lto.elf)
if [[ ${1:-} == --check ]]; then
    # Allow for toolchain and newlib-nano differences. Both profiles must fit.
    arm-none-eabi-size "$tmp/gc.elf" "$tmp/lto.elf" | awk '
        NR > 1 && ($1 + $2 > 12288 || $2 + $3 > 2048) {bad=1}
        END {if (bad || NR != 3) {print "Cortex-M4 linked budget exceeded or missing"; exit 1}}'
fi
