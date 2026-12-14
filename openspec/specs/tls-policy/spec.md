# tls-policy Specification

## Purpose

How a client names the peer it verifies, and the arrangement in which the name is checked without being announced.

## Requirements

### Requirement: A client can verify a name it does not announce

A client context SHALL accept a policy of omitting the `server_name` extension, and verification SHALL keep using the peer name the connection was opened for. The default SHALL announce.

#### Scenario: The name is checked but not announced

- **WHEN** a client context omits the extension and reaches a server whose default certificate carries the peer name
- **THEN** the handshake completes and the first flight carries no `server_name` extension

#### Scenario: A default certificate for another name fails

- **WHEN** the extension is omitted and the server's default certificate carries a different name
- **THEN** the handshake fails as a verification failure, and the call reports it

#### Scenario: The default announces

- **WHEN** a client context is opened without setting the policy
- **THEN** the first flight carries the peer name

#### Scenario: A server context is unaffected

- **WHEN** a context opened for the server role carries the policy
- **THEN** every connection is served as it was before
