#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 James Baldwin
# SPDX-License-Identifier: Apache-2.0

"""Repeat Linux benchmarks, compare medians, and optionally enforce local budgets."""

import argparse
import json
import math
import os
import platform
import re
import statistics
import subprocess
from pathlib import Path


def sample(directory: Path) -> dict[str, float]:
    metrics = {}
    for name in ("lifecycle", "contention"):
        output = subprocess.check_output([directory / f"microsal_{name}"], text=True, timeout=120)
        for line in output.splitlines():
            if name == "lifecycle":
                key, timing, unit = line.split()
                if unit != "ns/op":
                    raise ValueError(line)
                metrics[key + ".ns"] = float(timing)
            else:
                match = re.fullmatch(
                    r"(.+): (\d+) ops/s, p50 (\d+) ns, p95 (\d+) ns, p99 (\d+) ns, max (\d+) ns \((\d+) samples\)",
                    line,
                )
                if not match or int(match[7]) == 0:
                    raise ValueError(line)
                for index, field in enumerate(("ops", "p50", "p95", "p99", "max"), 2):
                    metrics[f"{match[1]}.{field}"] = float(match[index])
    if len(metrics) != 47 or any(not math.isfinite(v) or v <= 0 for v in metrics.values()):
        raise ValueError("missing or invalid benchmark metrics")
    return metrics


def regressions(current: dict, baseline: dict) -> list[str]:
    if current.keys() != baseline.keys():
        raise ValueError("benchmark metric sets differ")
    warnings = []
    for key, value in current.items():
        previous = baseline[key]
        if not math.isfinite(previous) or previous <= 0:
            raise ValueError(key)
        ratio = value / previous
        field = key.rsplit(".", 1)[1]
        if ((field == "ops" and ratio < 0.90) or (field == "p99" and ratio > 1.15)
                or (field == "ns" and ratio > 1.10)):
            warnings.append(f"{key} changed by {(ratio - 1) * 100:+.1f}%")
    return warnings


def environment(directory: Path) -> dict:
    cache = directory.parent / "CMakeCache.txt"
    settings = {}
    if cache.is_file():
        for line in cache.read_text().splitlines():
            key, _, value = line.partition("=")
            name = key.partition(":")[0]
            if name.startswith(("OSAL_", "CMAKE_CXX_FLAGS")) or name in (
                "CMAKE_BUILD_TYPE", "CMAKE_CXX_COMPILER", "CMAKE_CXX_STANDARD"
            ):
                settings[name] = value
    compiler = settings.get("CMAKE_CXX_COMPILER")
    cpu = re.search(r"^model name\s*:\s*(.+)$", Path("/proc/cpuinfo").read_text(), re.M)
    return {
        "cpu": cpu[1] if cpu else platform.machine(),
        "affinity": sorted(os.sched_getaffinity(0)),
        "compiler": subprocess.check_output([compiler, "--version"], text=True).splitlines()[0]
        if compiler else None,
        "configuration": settings,
        "warmups": 1,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, help="directory containing both benchmark executables")
    parser.add_argument("--runs", type=int, default=5)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--baseline", type=Path)
    parser.add_argument("--enforce", action="store_true", help="fail on regressions on a controlled runner")
    args = parser.parse_args()
    if args.runs < 1 or (args.enforce and not args.baseline):
        parser.error("use a positive run count and supply --baseline for --enforce")
    if args.baseline and args.output.resolve() == args.baseline.resolve():
        parser.error("choose an output separate from the baseline")
    directory = args.directory.resolve()
    report = {"platform": platform.platform(), "runs": args.runs, "environment": environment(directory)}
    if args.enforce and not report["environment"]["compiler"]:
        parser.error("enforcement requires benchmark executables in their CMake build tree")
    if args.baseline:
        previous = json.loads(args.baseline.read_text())
        for key, value in report.items():
            if previous.get(key) != value:
                parser.error(f"baseline {key} differs or is missing")
    sample(directory)  # Discard a full warmup before collecting medians.
    samples = [sample(directory) for _ in range(args.runs)]
    metrics = {key: statistics.median(row[key] for row in samples) for key in samples[0]}
    report.update(metrics=metrics, samples=samples)
    args.output.write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(report, indent=2))
    if args.baseline:
        warnings = regressions(metrics, previous["metrics"])
        for warning in warnings:
            print(warning)
        return int(args.enforce and bool(warnings))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
