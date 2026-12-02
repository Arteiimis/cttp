-- Ordinary binaries. `xmake run test_cttp` and `xmake run test_server` build
-- and run them; the exit code is the verdict, so any harness can call them.
cttp_binary("test_cttp", {"test_cttp.c", "harness.c"}, "cttp")
cttp_binary("test_server", {"test_server.c", "harness.c"}, "cttp_server")

-- The TLS suite speaks TLS from the client side with OpenSSL directly, so it
-- links cttp_tls and OpenSSL, and needs the certificate files at run time.
cttp_binary("test_tls", {"test_tls.c", "harness.c"}, {"cttp_tls", "cttp_server", "cttp_h2"})
target("test_tls")
  add_defines(
    "CTTP_TEST_CERT=\"" .. (path.join(os.projectdir(), "tests/cert.pem"):gsub("\\", "/")) .. "\"",
    "CTTP_TEST_KEY=\"" .. (path.join(os.projectdir(), "tests/key.pem"):gsub("\\", "/")) .. "\""
  )
  -- OpenSSL headers use __extension__, which -Wpedantic reports.
  add_cxflags("-Wno-language-extension-token", {force = true})
cttp_binary("test_h2", {"test_h2_hpack.c", "harness.c"}, "cttp_h2")
cttp_binary("test_h2_frame", {"test_h2_frame.c", "harness.c"}, "cttp_h2")
cttp_binary("test_h2_conn", {"test_h2_conn.c", "harness.c"}, "cttp_h2")
