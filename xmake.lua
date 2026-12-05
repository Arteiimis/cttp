add_rules("mode.debug", "mode.release")
add_rules("plugin.compile_commands.autoupdate", {outputdir = "./build"})

set_languages("c23")

option("cttp_toolchain")
    set_default("clang")
    set_values("clang", "gcc", "msvc")
option_end()

set_toolchains(get_config("cttp_toolchain"))

add_moduledirs("plugins")
add_plugindirs("plugins")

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
      target:add("cflags", "-Wno-language-extension-token", {force = true})
    end
  end)

function cttp_library(name, dir, deps)
  target(name)
    set_kind("static")
    add_files(dir .. "/*.c")
    add_includedirs("include", {public = true})
    add_rules("cttp.warnings")
    if deps then add_deps(deps) end
end

function cttp_binary(name, files, deps, on_demand)
  target(name)
    set_kind("binary")
    add_files(files)
    add_deps(deps)
    add_rules("cttp.warnings")
    if on_demand then set_default(false) end
end

cttp_library("cttp", "src/core")
target("cttp")
  add_headerfiles("include/(cttp/*.h)")

cttp_library("cttp_h2", "src/h2", "cttp")
target("cttp_h2")
  add_headerfiles("include/(cttp/h2.h)")

target("cttp_net")
  set_kind("static")
  add_rules("cttp.warnings")
  add_deps("cttp")
  add_files("src/net/net_common.c")
  if is_plat("windows") then
    add_files("src/net/net_winsock.c")
    add_syslinks("ws2_32", {public = true})
  else
    add_files("src/net/net_posix.c")
  end

local cttp_openssl = os.getenv("CTTP_OPENSSL")

cttp_library("cttp_tls", "src/tls", "cttp_net")
target("cttp_tls")
  add_headerfiles("include/(cttp/tls.h)")
  if is_plat("windows") then
    on_load(function (target)
      if not cttp_openssl then
        raise("CTTP_OPENSSL is not set: point it at an OpenSSL prefix, for example\n"
          .. "  setx CTTP_OPENSSL C:/OpenSSL-Win64\n"
          .. "then open a new shell so xmake sees the variable.")
      end
    end)
    local prefix = cttp_openssl or ""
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

cttp_library("cttp_server", "src/server", {"cttp_net", "cttp_h2"})

target("headers")
  set_kind("object")
  add_files("tests/headers/*.c")
  add_includedirs("include")
  add_rules("cttp.warnings")

includes("tests")
includes("examples")
includes("bench")
