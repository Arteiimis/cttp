cttp_binary("echo_server", "echo_server.c", "cttp")
cttp_binary("http_server", "http_server.c", {"cttp", "cttp_tls"})
