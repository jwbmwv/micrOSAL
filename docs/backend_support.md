# MicrOSAL 1.0.0 Backend Support Matrix

Tiers set maintenance priorities, not hardware qualification. The reference
profiles for [shared conformance](TestCoverage.md) are
Linux, POSIX, FreeRTOS and Zephyr. See the [release criteria](RELEASE_CONTRACT.md)
for the evidence required before publication.

## Support tiers

- **Tier 1:** primary release focus. Reference configurations run the
  shared portable-core checks and backend-specific regression suites.
- **Tier 2:** maintained integration. Reproducible reference environments run
  backend tests, but coverage and target qualification are narrower.
- **Integration:** source and integration contracts are provided; no complete
  release-level validation commitment is made.

A tier does not imply that every optional capability is available. The
[capability matrix](capability_matrix.md) defines compile-time feature support.
Evidence labels describe what was actually built or run; hosted profiles and
simulators are not physical hardware qualification.

| Backend/profile | Tier | Current evidence | Qualification boundary |
| --- | --- | --- | --- |
| FreeRTOS V11.1.0 | 1 — embedded | POSIX simulator tests in static and dynamic allocation modes; Cortex-M4F cross-build | No physical-board runtime or ISR timing evidence |
| Zephyr v3.7.0 LTS / v4.5.0 | 1 — embedded | `native_sim` and nRF52840 Renode CI profiles; v4.5.0 also has two-CPU QEMU SMP and Cortex-M0+ compile/link checks | No physical-board qualification |
| Linux | 1 — native development | Native CMake/CTest suite and package-consumer checks | Does not establish embedded real-time behavior |
| POSIX | 2 — portable development | Native CMake/CTest suite | Evidence is for the tested host and configuration |
| ThreadX v6.4.2 | 2 — maintained integration | Pinned SDK and Linux/GNU simulation-port tests | No board, ISR, or SMP qualification |
| NuttX (`sim/nsh`) | 2 — maintained integration | Simulator test application tracking upstream `main` | Record kernel and apps revisions; no deployed-board evidence |
| Bare-metal; RTEMS; INTEGRITY | Integration | Hosted helper or POSIX-profile regression tests | Not target SDK or physical-device validation |
| PX5; VxWorks; Micrium; ChibiOS; embOS; QNX; CMSIS-RTOS v1/v2 | Integration | Documented integration contracts | SDK/BSP-specific validation is not part of the current hosted release gate |

Physical Cortex-M qualification is pending for both embedded Tier 1 profiles.
