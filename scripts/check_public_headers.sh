#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CLANGXX="${CLANGXX:-clang++}"
CC="${CC:-clang}"

if ! command -v "$CLANGXX" >/dev/null 2>&1; then
    echo "ERROR: clang++ not found; set CLANGXX to a Clang C++ compiler." >&2
    exit 1
fi
if ! command -v "$CC" >/dev/null 2>&1; then
    echo "ERROR: clang C compiler not found; set CC to a Clang C compiler." >&2
    exit 1
fi

while IFS= read -r header; do
    relative="${header#"$ROOT/include/"}"
    printf '#include <%s>\nint main() {}\n' "$relative" |
        "$CLANGXX" -std=c++20 -Wall -Wextra -Wpedantic -Werror \
            -DOSAL_BACKEND_LINUX -I"$ROOT/include" -x c++ - -fsyntax-only
done < <(find "$ROOT/include/osal" -path '*/detail' -prune -o -name '*.hpp' -print | sort)

cat <<'EOF' |
#include <osal/osal.hpp>
#include <osal/bus/osal_signal.hpp>

int main()
{
    osal::mutex mutex;
    {
        osal::mutex::lock_guard lock{mutex};
    }
    osal::notification<1> note;
    (void)note.notify(42U);
    (void)note.wait(0U, osal::milliseconds{0});

    osal::osal_signal<std::uint32_t, 1U, 1U, osal::bus_backend_generic> topic;
    osal::subscriber_id subscriber = osal::invalid_subscriber_id;
    (void)topic.subscribe(subscriber);
}
EOF
    "$CLANGXX" -std=c++20 -Wall -Wextra -Wpedantic -Werror \
        -DOSAL_BACKEND_LINUX -DOSAL_CFG_WARN_UNCHECKED=1 -I"$ROOT/include" \
        -x c++ - -fsyntax-only

printf '#include <osal/osal_c.h>\nint main(void) { return 0; }\n' |
    "$CC" -std=c11 -Wall -Wextra -Wpedantic -Werror -I"$ROOT/include" -x c - -fsyntax-only

tmp_output="$(mktemp)"
trap 'rm -f "$tmp_output"' EXIT
if printf '#include <osal/mutex.hpp>\nvoid unchecked(osal::mutex& m) { m.lock(); }\n' |
    "$CLANGXX" -std=c++20 -Werror=deprecated-declarations \
        -DOSAL_BACKEND_LINUX -DOSAL_CFG_WARN_UNCHECKED=1 -I"$ROOT/include" \
        -x c++ - -fsyntax-only >"$tmp_output" 2>&1; then
    echo "ERROR: unchecked mutex use did not produce a deprecation error." >&2
    exit 1
fi
if ! grep -Fq 'Use checked_lock()' "$tmp_output"; then
    cat "$tmp_output" >&2
    echo "ERROR: unchecked mutex use failed for an unexpected reason." >&2
    exit 1
fi

if printf '#include <osal/backends.hpp>\n' |
    "$CLANGXX" -std=c++20 -DOSAL_BACKEND_LINUX -DOSAL_FR_MAX_THREADS=8 \
        -I"$ROOT/include" -x c++ - -fsyntax-only >"$tmp_output" 2>&1; then
    echo "ERROR: obsolete OSAL_FR_MAX_THREADS was not rejected." >&2
    exit 1
fi
if ! grep -Fq 'OSAL_FR_MAX_* is not a valid setting' "$tmp_output"; then
    cat "$tmp_output" >&2
    echo "ERROR: obsolete FreeRTOS setting failed for an unexpected reason." >&2
    exit 1
fi

echo "Public headers and checked adapters compile cleanly; direct unchecked calls remain deprecated."
