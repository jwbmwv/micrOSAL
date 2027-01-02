# Contributing to MicrOSAL

## Getting started

Use a C++20 compiler, CMake 3.25 or newer, Ninja, and Bash for the shared
micrOSAL, microLA, and microHAL contributor workflow. MicrOSAL's hosted presets
default to Linux. Test dependencies are fetched by CMake.

The manual library configuration still supports CMake 3.16 or newer; presets
are contributor tooling, not a new requirement for downstream consumers.

## Build and test

Run these commands from the repository root:

```bash
cmake --preset host-debug
cmake --build --preset host-debug --parallel 2
ctest --preset host-debug
```

Use `host-release` in all three commands for an optimized build. Both presets
enable tests and examples, export a compilation database, and write to
`build/<preset>`. Tests fail if none are registered and print failures.
Existing manual builds and backend-specific workflows remain supported.

For another hosted backend, override the selection when configuring:

```bash
cmake --preset host-debug -DOSAL_BACKEND=POSIX
```

Reconfigure with `-DOSAL_BACKEND=LINUX` to restore the default selection in an
existing build directory. RTOS integrations require their own SDKs and test
flows; see the [backend integration guide](docs/backend_integration.md).

## Formatting and static analysis

```bash
CLANG_FORMAT=clang-format-18 bash scripts/format.sh --check
BUILD_DIR=build/host-debug CLANG_TIDY=clang-tidy-18 bash scripts/tidy.sh
```

Omit `--check` to apply formatting. MicrOSAL uses its own `.clang-format`,
`.clang-tidy`, and `.editorconfig` settings. Limit analysis with
`TIDY_INCLUDE_REGEX` when appropriate. See CI for required and advisory checks.

## Documentation

Start at the [documentation index](docs/README.md). With Doxygen 1.9.8+ and Graphviz
installed:

```bash
bash scripts/generate_docs.sh
```

Generated HTML is at `docs/doxygen/html/index.html`; diagnostics are retained in
`docs/doxygen/doxygen-warnings.log`. Generation or missing-output failures are
errors. Existing Doxygen warnings are reported separately, not promoted to a
new documentation-coverage gate. Generated output must not be committed.

Document public contracts at declarations and implementation reasoning only
where needed. Update directly affected documentation alongside code changes.

## Pull requests and release checks

- Follow the architecture and change rules in [AGENTS.md](AGENTS.md).
- Preserve APIs, backend capabilities, allocation, lifetime, and ISR contracts.
- Run relevant tests and report exact commands, compiler, backend, and build type.
- Keep existing CI job identifiers and specialized backend checks intact.
- Report skipped checks and unrelated failures; hosted tests are not hardware proof.
- Follow the [pre-merge checklist](docs/CI_PREMERGE_CHECKLIST.md) and
  [release contract](docs/RELEASE_CONTRACT.md) for release validation.
- Keep version-bearing files synchronized as required by the agent rules.

## Contribution licensing

Submit only material you have the right to contribute under the
[Apache License 2.0](LICENSE). First-party contributions use Apache-2.0
exclusively. Preserve third-party notices and identify the origin and
license of any bundled dependency. Follow the [file header rules](AGENTS.md)
and run `python3 scripts/check_licenses.py` with REUSE installed.
