# SPDX-FileCopyrightText: 2026 James Baldwin
# SPDX-License-Identifier: Apache-2.0

"""Check the canonical license, per-file licensing, and package declarations."""

import ast
import hashlib
import json
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
APACHE = "Apache-2.0"
# https://www.apache.org/licenses/LICENSE-2.0.txt (LF line endings)
APACHE_SHA256 = "cfc7749b96f63bd31c3c42b5c471bf756814053e847c10f3eb003417bc523d30"
EXCEPTIONS = {"tests/nuttx/vendor/doctest/doctest/doctest.h": "MIT"}


def check_header(file: Path) -> None:
    """Require both SPDX header lines for first-party sources and build scripts."""
    source = {
        ".c", ".h", ".cpp", ".hpp", ".inl", ".inc", ".ld", ".overlay",
        ".cmake", ".in", ".conf", ".resc", ".yml", ".yaml", ".sh",
        ".bat", ".ps1", ".py",
    }
    build = {"CMakeLists.txt", "Makefile", "Kconfig", "Dockerfile", "Doxyfile"}
    if file.suffix not in source and file.name not in build:
        return
    with file.open(encoding="utf-8-sig") as stream:
        first = stream.readline()
        if first.startswith("#!"):
            first = stream.readline()
        second = stream.readline()
    if "SPDX-FileCopyrightText" + ": " not in first or "SPDX-License-Identifier" + ": " + APACHE not in second:
        sys.exit(f"{file} needs the standard two-line SPDX header")


def check() -> None:
    """Reject policy violations even when their license is valid under REUSE."""
    for name in ("LICENSE", "LICENSES/Apache-2.0.txt"):
        data = (ROOT / name).read_bytes().replace(b"\r\n", b"\n")
        if hashlib.sha256(data).hexdigest() != APACHE_SHA256:
            sys.exit(f"{name} differs from the official Apache License 2.0")

    notice = (ROOT / "NOTICE").read_text(encoding="utf-8")
    if "Apache License, Version 2.0" not in notice:
        sys.exit("NOTICE must identify Apache License 2.0")

    command = ["reuse", "--no-multiprocessing"]
    subprocess.run([*command, "lint"], cwd=ROOT, check=True)
    report = subprocess.check_output([*command, "spdx"], cwd=ROOT, encoding="utf-8")
    # REUSE emits SPDX tag-value records, including REUSE.toml annotations.
    records = {}
    for line in report.splitlines():
        if line.startswith("FileName: "):
            path = line.removeprefix("FileName: ").removeprefix("./")
            records[path] = set()
        elif line.startswith("LicenseInfoInFile: "):
            records[path].add(line.removeprefix("LicenseInfoInFile: "))
    if "CMakeLists.txt" not in records:
        sys.exit("Incomplete REUSE file inventory")
    for path, licenses in records.items():
        expected = EXCEPTIONS.get(path, APACHE)
        if licenses != {expected}:
            sys.exit(f"{path} must use {expected}, found {sorted(licenses)}")
        file = ROOT / path
        if path not in EXCEPTIONS:
            check_header(file)
        if file.name == "vcpkg.json":
            if json.loads(file.read_text(encoding="utf-8")).get("license") != APACHE:
                sys.exit(f"{path} must declare {APACHE}")
        elif file.name == "conanfile.py":
            tree = ast.parse(file.read_text(encoding="utf-8"))
            declarations = [
                ast.literal_eval(node.value)
                for node in ast.walk(tree)
                if isinstance(node, ast.Assign)
                and any(isinstance(t, ast.Name) and t.id == "license" for t in node.targets)
            ]
            if declarations != [APACHE]:
                sys.exit(f"{path} must declare {APACHE}")
    for path, license_id in EXCEPTIONS.items():
        if path not in records or f"LICENSES/{license_id}.txt" not in notice:
            sys.exit(f"Review bundled dependency and attribution for {path}")
    print(f"License policy verified for {len(records)} files.")


if __name__ == "__main__":
    check()
