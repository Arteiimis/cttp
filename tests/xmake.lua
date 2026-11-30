target("test_cttp")
  set_kind("binary")
  add_files("*.c")
  add_deps("cttp")
  add_cflags(
      "-Wall", "-Wextra", "-Wpedantic", "-Wshadow", "-Wstrict-prototypes",
      "-Wmissing-prototypes", "-Wvla", "-Wcast-qual", "-Wundef", "-Wconversion"
    )
