# MicrOSAL Documentation

## Overview

- [Project README](../README.md): features, usage, and requirements.
- [Design](design.md): architecture and core invariants.
- [Release contract](RELEASE_CONTRACT.md): API stability and release boundaries.

## Development

- [Contributing](../CONTRIBUTING.md): shared hosted presets, formatting,
  static analysis, documentation, and pull-request checks.
- [Pre-merge checklist](CI_PREMERGE_CHECKLIST.md): exact CI validation commands.
- [Test coverage](TestCoverage.md): validation scope.
- [Timeout audit](timeout_audit.md) covers wait budgets and backend error differences.
- [RAM measurements](memory_measurements.md) covers hosted and Cortex-M4 layouts.
- [Scripts](../scripts/README.md): configuration and memory-reporting tools.

## API documentation

- [C API](c_api.md): pure-C wrappers and ownership rules.
- [Configuration](configuration.md): build options and resource limits.
- [Threading model](threading_model.md): concurrency, storage, and lifecycle.
- [Bus overview](bus/bus_overview.md): optional channels and signals.

Generate the API reference with Doxygen and Graphviz:

```bash
bash scripts/generate_docs.sh
```

Open `docs/doxygen/html/index.html`. Warnings are retained in
`docs/doxygen/doxygen-warnings.log`; generated output is not committed.

## Integration and support

- [Backend integration](backend_integration.md): porting and SDK setup.
- [Backend support](backend_support.md): tested configurations.
- [Capabilities](capability_matrix.md): backend feature availability.
- [Examples](../examples/): hosted and backend-specific usage.
- [Diagrams](diagrams/README.md): architecture diagrams and generation.
