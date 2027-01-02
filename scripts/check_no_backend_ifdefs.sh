#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 James Baldwin
# SPDX-License-Identifier: Apache-2.0

set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
violations=0

# Keep backend selection in traits; allow only backend adapters, optional
# native TLS/IRQ surfaces, bus-specific dispatch, and libc/compiler shims.
while IFS=: read -r file line text; do
    relative="${file#"$root"/}"
    case "$relative" in
        include/microsal/backends.hpp|include/microsal/backend_traits.hpp|include/microsal/capabilities.hpp|\
        include/microsal/irq_mask_guard.hpp|include/microsal/thread_local_data.hpp|include/microsal/types.hpp|\
        include/microsal/detail/atomic_compat.hpp|include/microsal/bus/*)
            ;;
        *)
            printf '%s:%s: backend conditional outside the allowlist: %s\n' "$relative" "$line" "$text" >&2
            violations=1
            ;;
    esac
done < <(grep -RInE '^[[:space:]]*#[[:space:]]*(if|ifdef|ifndef|elif).*OSAL_BACKEND_' \
    "$root/include/microsal" --include='*.hpp' || true)

if ((violations)); then
    exit 1
fi

printf 'No backend conditionals outside the documented allowlist.\n'
