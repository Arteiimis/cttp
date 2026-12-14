# diagnostics Specification

## Purpose

The counters and the failure reasons a caller reads to tell a pool that is working from one that is not, and an expired certificate from a refused protocol version.

## Requirements

### Requirement: A client reports what it did with its connections

A client SHALL report the dials it made, the connections it reused and the calls that ended at a deadline, and the numbers SHALL be that client's own at the moment of the call.

#### Scenario: A reused connection is counted as a reuse

- **WHEN** two calls to one authority finish one after the other
- **THEN** the client reports one dial and one reuse

#### Scenario: A deadline is counted as an expiry

- **WHEN** a call ends because a read or a write deadline expired
- **THEN** the client reports one more expiry, and the call's result says it ended at a deadline

#### Scenario: The counters do not reset

- **WHEN** the poll loop runs between two reads of the counters
- **THEN** no number has decreased

### Requirement: A failed handshake reports the reason the TLS layer gave

When a handshake fails, the caller SHALL be able to read the reason the TLS layer reported — an expired certificate, a name that did not match, an authority that is not trusted — and not only the single code this layer flattens it to.

#### Scenario: An expired certificate is named

- **WHEN** the peer presents a certificate whose validity has passed
- **THEN** the reason reads as an expired certificate

#### Scenario: A name mismatch is named

- **WHEN** the peer presents a certificate for another name
- **THEN** the reason reads as a name that did not match

#### Scenario: The reason lives as long as the call

- **WHEN** the caller reads the reason inside the last callback of a failed call
- **THEN** it is valid, and it is not after that callback returns
