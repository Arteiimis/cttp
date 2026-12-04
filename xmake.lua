add_rules("mode.debug", "mode.release")
add_rules("plugin.compile_commands.autoupdate", {outputdir = "./build"})

set_languages("c23")

-- clang stays the default; the option exists so the same tree builds under gcc
-- and MSVC. The choice is recorded in the build directory, so one `xmake f
-- --cttp_toolchain=msvc` holds until the next configure.
option("cttp_toolchain")
    set_default("clang")
    set_values("clang", "gcc", "msvc")
option_end()

set_toolchains(get_config("cttp_toolchain"))

add_plugindirs("plugins")

-- Every target shares this warning set, so it stays a rule. on_config rather
-- than on_load: the compiler is not resolved until the target is configured,
-- and MSVC spells the same intent /W4.
rule("cttp.warnings")
  on_config(function (target)
    if target:has_tool("cc", "cl") then
      target:add("cflags", "/W4", {force = true})
      return
    end
    for _, flag in ipairs({
      "-Wall", "-Wextra", "-Wpedantic", "-Wshadow", "-Wstrict-prototypes",
      "-Wmissing-prototypes", "-Wvla", "-Wcast-qual", "-Wundef", "-Wconversion"
    }) do
      target:add("cflags", flag, {force = true})
    end
    if target:has_tool("cc", "clang") then
      -- OpenSSL headers use __extension__, which -Wpedantic reports.
      target:add("cflags", "-Wno-language-extension-token", {force = true})
    end
  end)

-- One library per layer and one directory per library: a source file joins a
-- layer by where it lives, not by what it is called.
function cttp_library(name, dir, deps)
  target(name)
    set_kind("static")
    add_files(dir .. "/*.c")
    add_includedirs("include", {public = true})
    add_rules("cttp.warnings")
    if deps then add_deps(deps) end
end

-- Binaries outside a bare `xmake`: `xmake run <name>` still builds them, and
-- `xmake --all` builds the whole tree.
function cttp_binary(name, files, deps, on_demand)
  target(name)
    set_kind("binary")
    add_files(files)
    add_deps(deps)
    add_rules("cttp.warnings")
    if on_demand then set_default(false) end
end

-- Core: parses and writes bytes, calls nothing outside the C library.
-- `xmake nodeps` proves the archive names no platform symbol.
cttp_library("cttp", "src/core")
target("cttp")
  add_headerfiles("include/(cttp/*.h)")

-- HTTP/2: frames, HPACK and the connection state machine. No socket, no OS call,
-- so the whole layer is testable by feeding bytes.
cttp_library("cttp_h2", "src/h2", "cttp")
target("cttp_h2")
  add_headerfiles("include/(cttp/cttp_h2.h)")

-- Platform: everything cttp calls outside the C library, one file per OS. The
-- only target whose file list depends on the platform.
target("cttp_net")
  set_kind("static")
  add_rules("cttp.warnings")
  add_deps("cttp")
  add_files("src/net/cttp_net_common.c")
  if is_plat("windows") then
    add_files("src/net/cttp_net_winsock.c")
    add_syslinks("ws2_32", {public = true})
  else
    add_files("src/net/cttp_net_posix.c")
  end

-- TLS: OpenSSL glue, optional. The prefix comes from CTTP_OPENSSL on every
-- platform: on Windows there is no other place to look, and on POSIX it is how a
-- developer or a CI runner points at a brew or a custom build. Unset on POSIX
-- means the system headers and the system ssl/crypto.
local cttp_openssl = os.getenv("CTTP_OPENSSL")

cttp_library("cttp_tls", "src/tls", "cttp_net")
target("cttp_tls")
  add_headerfiles("include/(cttp/cttp_tls.h)")
  if is_plat("windows") then
    -- on_load rather than on_config: a configured build directory would
    -- otherwise build against "/include" without ever asking.
    on_load(function (target)
      if not cttp_openssl then
        raise("CTTP_OPENSSL is not set: point it at an OpenSSL prefix, for example\n"
          .. "  setx CTTP_OPENSSL C:/OpenSSL-Win64\n"
          .. "then open a new shell so xmake sees the variable.")
      end
    end)
    local prefix = cttp_openssl or "" -- on_load above refuses the nil case
    add_includedirs(prefix .. "/include", {public = true})
    add_linkdirs(prefix .. "/lib/VC/x64/MD", {public = true})
    add_links("libssl", "libcrypto", {public = true})
    add_runenvs("PATH", prefix .. ";" .. prefix .. "/bin", {prefix = true})
  else
    if cttp_openssl then
      add_includedirs(cttp_openssl .. "/include", {public = true})
      add_linkdirs(cttp_openssl .. "/lib", {public = true})
      if os.isdir(cttp_openssl .. "/lib64") then
        add_linkdirs(cttp_openssl .. "/lib64", {public = true})
      end
    end
    add_links("ssl", "crypto", {public = true})
  end

-- Server: keep-alive, pipelining and framing on top of the platform layer.
cttp_library("cttp_server", "src/server", {"cttp_net", "cttp_h2"})

includes("tests")
includes("examples")
includes("bench")
