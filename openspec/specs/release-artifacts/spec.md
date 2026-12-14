# release-artifacts Specification

## Purpose

What a tag publishes beyond source: archives a caller can link without compiling this tree or building the dependency the archive was linked against.

## Requirements

### Requirement: A tag publishes one archive per named toolchain

A release SHALL publish one archive for each toolchain the project names, each built from the tagged commit, and each tested in the run that publishes it.

#### Scenario: Every named toolchain has an archive

- **WHEN** a tag is pushed
- **THEN** the release carries one archive per toolchain the project names, and none of them is compiled anywhere but in that run

#### Scenario: An archive that fails its tests is not published

- **WHEN** a toolchain builds but its tests fail
- **THEN** that archive is not published

### Requirement: The checksum names the bytes that were tested

Each archive SHALL be published with a checksum, and the bytes behind that checksum SHALL be the bytes the publishing run built and tested.

#### Scenario: A checksum matches its archive

- **WHEN** a caller downloads an archive and its checksum
- **THEN** the checksum of the archive matches the published value

### Requirement: The Android archive names the static OpenSSL it linked

The Android archive SHALL name the exact static OpenSSL it linked, because that build travels inside the archive and the source archive does not carry it.

#### Scenario: The dependency is recoverable from the release

- **WHEN** a caller reads the Android archive's description
- **THEN** the OpenSSL build it linked is named precisely enough to obtain the same one
