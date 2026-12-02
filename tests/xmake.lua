-- Ordinary binaries. `xmake run test_cttp` and `xmake run test_server` build
-- and run them; the exit code is the verdict, so any harness can call them.
cttp_binary("test_cttp", {"test_cttp.c", "harness.c"}, "cttp")
cttp_binary("test_server", {"test_server.c", "harness.c"}, "cttp_server")
cttp_binary("test_h2", {"test_h2_hpack.c", "harness.c"}, "cttp_h2")
cttp_binary("test_h2_frame", {"test_h2_frame.c", "harness.c"}, "cttp_h2")
cttp_binary("test_h2_conn", {"test_h2_conn.c", "harness.c"}, "cttp_h2")
