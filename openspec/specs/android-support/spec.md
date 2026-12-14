# android-support Specification

## Purpose

What the Android target is proven to do, and where that proof runs before a release carries it.

## Requirements

### Requirement: The whole suite runs on an Android device tier on a schedule

The suite SHALL run on an API 35 emulator from CI on a schedule, every test in it, and the size of that selection SHALL be asserted so a suite that silently lost a case cannot pass.

#### Scenario: The scheduled run executes every test

- **WHEN** the scheduled trigger fires
- **THEN** every test the suite carries runs on the emulator and the run reports its count

#### Scenario: A lost test fails the run

- **WHEN** the selection carries fewer tests than the run expects
- **THEN** the job exits with the selection error rather than reporting green

#### Scenario: A clock test that fails is visible

- **WHEN** a test whose assertion is the clock fails on the emulator
- **THEN** the run is red and names it, rather than skipping it

### Requirement: A pull request that changes a platform path verifies it on the device

A pull request touching the platform layer, the TLS layer, the build or the tests SHALL run the suite on the emulator without the tests whose assertion is the clock, and one that touches none of those SHALL not.

#### Scenario: A change under the platform layer runs there

- **WHEN** a pull request changes `src/net/`, `src/tls/`, `xmake.lua` or `tests/`
- **THEN** the emulator job runs the suite minus the clock tests, with that smaller selection's count asserted

#### Scenario: A change elsewhere pays nothing

- **WHEN** a pull request changes only documentation
- **THEN** the emulator job does not run

### Requirement: The suite resolves its fixture paths where it runs

The test binary SHALL find its certificate and key on the device at run time rather than through a path fixed when it was built.

#### Scenario: The TLS cases run on the device

- **WHEN** the suite starts on the emulator
- **THEN** the cases that need a certificate read it from the device, and none of them fails because a build-time path does not exist
