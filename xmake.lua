add_rules("mode.debug", "mode.release")
add_rules("plugin.compile_commands.autoupdate", {outputdir = "./build"})

set_languages("c23")
set_toolchains("clang")

add_plugindirs("plugins")

target("cttp")
  set_kind("static")
  add_files("src/cttp_*.c")
  add_includedirs("include", {public = true})
  add_cflags(
      "-Wall", "-Wextra", "-Wpedantic", "-Wshadow", "-Wstrict-prototypes",
      "-Wmissing-prototypes", "-Wvla", "-Wcast-qual", "-Wundef", "-Wconversion"
    )

includes("tests")
includes("examples")
