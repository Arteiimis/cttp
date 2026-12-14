# client-abi Specification

## Purpose

What a version of this library promises a binary that has already linked: which layouts may grow, which symbols are public, and how a caller learns that it and the library agree.

## Requirements

### Requirement: A caller declares which version of a configuration struct it built

Every configuration struct a caller fills in SHALL begin with a version word, and a call SHALL read only the fields that word covers. A word of zero, or one newer than the library knows, SHALL be refused before any other field is read.

#### Scenario: The current version reads every field

- **WHEN** a caller sets the version word to the one the header declares and fills every field
- **THEN** the call reads them all and starts the client

#### Scenario: A zero version is refused

- **WHEN** a caller passes a zeroed configuration struct
- **THEN** the call answers with an error and reads nothing past the version word

#### Scenario: An older version is read as its own prefix

- **WHEN** a caller sets the version word of an earlier release and fills only the fields that release had
- **THEN** the call reads those fields and applies the documented default to every field added since

#### Scenario: A newer version is refused

- **WHEN** a caller sets a version word newer than this library knows
- **THEN** the call answers with an error rather than read fields it cannot name

#### Scenario: A transport table declares its version

- **WHEN** a process installs a transport table whose version word is zero or newer than this library knows
- **THEN** the install answers with an error and the table already installed stays in place

### Requirement: The public symbol set is declared and checked

The archive SHALL export only the symbols this tree declares, and a symbol that acquires external linkage without that declaration SHALL fail the checks the project runs before a release.

#### Scenario: A stray export fails the check

- **WHEN** a function gains external linkage without being added to the declared list
- **THEN** the check names it and the run fails

#### Scenario: Every declared symbol is exported

- **WHEN** the declared list and the dynamic symbol table agree
- **THEN** the check passes and names what it compared

### Requirement: A caller built against an earlier release still links and runs

The suite SHALL build a program against the previous release's headers, link it against the archive this tree produces, and run it, so that a layout or symbol change is a failing test rather than a caller's crash.

#### Scenario: The previous release's caller runs against this tree

- **WHEN** the cross-version program is built from the previous tag's headers and linked against the current archive
- **THEN** it opens a client, sends one call and finishes it

#### Scenario: A moved field fails the test

- **WHEN** a field is inserted, a type changes size or a symbol is renamed within one version
- **THEN** the cross-version program fails to link or fails its check, and the run reports it

### Requirement: The layout of a struct a caller allocates whole is pinned

For every type a caller allocates whole — a head, a message, a parsed request, a parsed response — the size of the type and the offset of each public field SHALL be recorded and checked, because a field there moves a layout no version word can declare.

#### Scenario: An appended field is a failing check

- **WHEN** a field is appended to a type a caller allocates whole
- **THEN** the recorded size or offset disagrees and the run fails before the release

#### Scenario: The record matches the headers

- **WHEN** the headers and the recorded sizes and offsets agree
- **THEN** the check passes
