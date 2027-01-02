#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 James Baldwin
# SPDX-License-Identifier: Apache-2.0

set -euo pipefail

if [[ $# -ne 0 ]]; then
    echo "Usage: bash scripts/generate_docs.sh" >&2
    exit 1
fi

REPO_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$REPO_ROOT"
DOXYGEN="${DOXYGEN:-doxygen}"

for tool in "$DOXYGEN" dot; do
    if ! command -v "$tool" &>/dev/null; then
        echo "Error: $tool not found. Install Doxygen and Graphviz." >&2
        exit 1
    fi
done

mkdir -p docs/doxygen
rm -f docs/doxygen/html/index.html
WARNINGS_LOG="docs/doxygen/doxygen-warnings.log"
if "$DOXYGEN" Doxyfile 2>"$WARNINGS_LOG"; then
    if [[ ! -s docs/doxygen/html/index.html ]]; then
        echo "Error: Doxygen did not generate docs/doxygen/html/index.html." >&2
        exit 1
    fi
else
    status=$?
    cat "$WARNINGS_LOG" >&2
    exit "$status"
fi

if [[ -s "$WARNINGS_LOG" ]]; then
    echo "Doxygen warnings: $REPO_ROOT/$WARNINGS_LOG" >&2
fi
echo "Documentation: $REPO_ROOT/docs/doxygen/html/index.html"
