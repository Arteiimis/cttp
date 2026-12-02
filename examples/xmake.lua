-- echo_server calls sockets itself: it is the demo of what the core layer needs
-- from a caller, so it links cttp only and carries its own platform link.
cttp_binary("echo_server", "echo_server.c", "cttp", true)
if is_plat("windows") then
  target("echo_server")
    add_syslinks("ws2_32")
end

-- The TLS demo links OpenSSL through cttp_tls; plain http still works without
-- a certificate on the command line.
cttp_binary("http_server", "http_server.c", {"cttp_server", "cttp_tls"}, true)
