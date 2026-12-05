cttp_binary("echo_server", "echo_server.c", {"cttp_net"}, true)

cttp_binary("http_server", "http_server.c", {"cttp_server", "cttp_tls"}, true)
