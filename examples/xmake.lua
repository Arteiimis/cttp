-- echo_server drives the platform layer: it is the demo of what cttp_net takes
-- care of, so it links the net layer and no longer carries its own ifdefs.
cttp_binary("echo_server", "echo_server.c", {"cttp_net"}, true)

-- The TLS demo links OpenSSL through cttp_tls; plain http still works without
-- a certificate on the command line.
cttp_binary("http_server", "http_server.c", {"cttp_server", "cttp_tls"}, true)
