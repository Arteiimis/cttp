add_rules("mode.debug", "mode.release")
add_rules("plugin.compile_commands.autoupdate", { outputdir = "./build" })

set_languages("c23")
set_toolchains("clang")

local c_warnings = {
  "-Wall", "-Wextra", "-Wpedantic", "-Wshadow",
  "-Wstrict-prototypes", "-Wmissing-prototypes",
  "-Wvla", "-Wcast-qual", "-Wundef", "-Wconversion"
}

target("cttp")
  set_kind("static")
  add_files("src/cttp_*.c")
  add_includedirs("include", {public = true})
  for _, flag in ipairs(c_warnings) do
    add_cflags(flag, {force = true})
  end

target("test_cttp")
  set_kind("binary")
  add_files("tests/test_cttp.c")
  add_deps("cttp")

target("echo_server")
  set_kind("binary")
  add_files("examples/echo_server.c")
  add_deps("cttp")
  if is_plat("windows") then
    add_syslinks("ws2_32")
  end

task("nodeps")
  set_menu {
    usage = "xmake nodeps",
    description = "Verify the built library references no platform symbols.",
    options = {}
  }
  on_run(function ()
    local lib = os.files("build/**/cttp.lib")[1] or os.files("build/**/libcttp.a")[1]
    if not lib then raise("cttp: build the library first") end
    local out = os.iorunv("llvm-nm", {"--undefined-only", path.absolute(lib)})
    local allowed = {
      memchr = true, memcmp = true, memcpy = true,
      memmove = true, memset = true, strlen = true
    }
    local bad = {}
    local lines = 0
    for line in out:gmatch("[^\n]+") do
      lines = lines + 1
      local sym = line:match("^%s+U%s+(%S+)%s*$")
      if sym and not sym:startswith("cttp_") and not allowed[sym] then
        table.insert(bad, sym)
      end
    end
    if lines == 0 then raise("cttp: llvm-nm produced no output for " .. lib) end
    if #bad > 0 then raise("cttp: unexpected external symbols: " .. table.concat(bad, ", ")) end
    print(string.format("cttp: %d symbols checked, no platform symbols in %s", lines, lib))
  end)
