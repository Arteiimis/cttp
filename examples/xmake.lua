target("echo_server")
  set_kind("binary")
  add_files("*.c")
  add_deps("cttp")
  if is_plat("windows") then
    add_syslinks("ws2_32")
  end
  add_cflags(
      "-Wall", "-Wextra", "-Wpedantic", "-Wshadow", "-Wstrict-prototypes",
      "-Wmissing-prototypes", "-Wvla", "-Wcast-qual", "-Wundef", "-Wconversion"
    )
