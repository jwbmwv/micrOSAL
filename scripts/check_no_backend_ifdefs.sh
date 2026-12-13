#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
violations=0

# Keep backend selection in traits; allow only backend adapters, optional
# native TLS/IRQ surfaces, bus-specific dispatch, and libc/compiler shims.
while IFS=: read -r file line text; do
    relative="${file#"$root"/}"
    case "$relative" in
        include/osal/backends.hpp|include/osal/backend_traits.hpp|include/osal/capabilities.hpp|\
        include/osal/irq_mask_guard.hpp|include/osal/thread_local_data.hpp|include/osal/types.hpp|\
        include/osal/detail/atomic_compat.hpp|include/osal/bus/*)
            ;;
        *)
            printf '%s:%s: backend conditional outside the allowlist: %s\n' "$relative" "$line" "$text" >&2
            violations=1
            ;;
    esac
done < <(grep -RInE '^[[:space:]]*#[[:space:]]*(if|ifdef|ifndef|elif).*OSAL_BACKEND_' \
    "$root/include/osal" --include='*.hpp' || true)

if ((violations)); then
    exit 1
fi

printf 'No backend conditionals outside the documented allowlist.\n'
