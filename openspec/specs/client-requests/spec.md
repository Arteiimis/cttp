# client-requests Specification

## Purpose

How a request's head and body reach the wire: written together, or with the body held back until the server has judged the head.

## Requirements

### Requirement: A request is written whole unless the caller asks otherwise

By default a client SHALL write the head and the body in one exchange, without waiting for the server to react to the head.

#### Scenario: The default writes both

- **WHEN** a call carries a body and the client was not asked to wait
- **THEN** the server receives the head and the body without an intervening round trip

### Requirement: The body waits for the server's verdict when asked

A client that is asked to wait SHALL write the head alone, then write the body after an interim `1xx`. A final response SHALL end the call with no body written. The wait SHALL be bounded, and its expiry SHALL send the body rather than fail the call.

#### Scenario: The server asks for the body

- **WHEN** the server answers the head with an interim response
- **THEN** the client writes the body and the exchange completes

#### Scenario: The server refuses the head

- **WHEN** the server answers the head with a final status
- **THEN** no body is written and the call reports that status

#### Scenario: The server never answers

- **WHEN** the server ignores the expectation and the bound on the wait expires
- **THEN** the client writes the body and the exchange completes, and the call does not report the expiry as a failure
