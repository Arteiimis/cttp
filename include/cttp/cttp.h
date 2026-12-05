/**
 * @file cttp.h
 * @brief The whole public API, in one include.
 *
 * Every layer also ships its own header, for a translation unit that wants less
 * than everything: core.h (HTTP/1.1 parsing and composing), net.h (sockets and
 * clocks), h2.h (frames, HPACK, the connection), tls.h (OpenSSL under the socket
 * layer), server.h (h1 and h2 on one port) and client.h (h1 in the other
 * direction). Each of those includes core.h and nothing else from the library, so
 * including two of them never pulls in a third and no header reaches back here.
 */
#ifndef CTTP_H
#define CTTP_H

#include "cttp/core.h"

#include "cttp/net.h"
#include "cttp/h2.h"
#include "cttp/tls.h"
#include "cttp/server.h"
#include "cttp/client.h"

#endif
