add_rules("mode.debug", "mode.release")
add_rules("plugin.compile_commands.autoupdate", {outputdir = "./build"})

set_languages("c23")
set_toolchains("clang")

add_plugindirs("plugins")

-- Six targets share this list, so the indirection now earns its keep.
rule("cttp.warnings")
  on_load(function (target)
    for _, flag in ipairs({
      "-Wall", "-Wextra", "-Wpedantic", "-Wshadow", "-Wstrict-prototypes",
      "-Wmissing-prototypes", "-Wvla", "-Wcast-qual", "-Wundef", "-Wconversion"
    }) do
      target:add("cflags", flag, {force = true})
    end
  end)

target("cttp")
  set_kind("static")
  add_files("src/cttp_*.c")
  add_includedirs("include", {public = true})
  add_rules("cttp.warnings")

-- The platform layer. Everything cttp calls outside the C library lives here.
target("cttp_net")
  set_kind("static")
  add_files("src/server/*.c")
  if is_plat("windows") then
    add_files("src/net/cttp_net_winsock.c")
    add_syslinks("ws2_32", {public = true})
  else
    add_files("src/net/cttp_net_posix.c")
  end
  add_deps("cttp")
  add_rules("cttp.warnings")

includes("tests")
includes("examples")
includes("bench")
