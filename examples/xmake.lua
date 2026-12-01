target("echo_server")
  set_kind("binary")
  add_files("echo_server.c")
  add_deps("cttp")
  add_rules("cttp.warnings")
  if is_plat("windows") then
    add_syslinks("ws2_32")
  end

target("http_server")
  set_kind("binary")
  add_files("http_server.c")
  add_deps("cttp_net")
  add_rules("cttp.warnings")
