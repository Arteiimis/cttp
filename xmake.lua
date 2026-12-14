add_rules("mode.debug", "mode.release")
add_rules("plugin.compile_commands.autoupdate", {outputdir = "./build"})

set_languages("c23")

option("cttp_toolchain")
  set_default("clang")
  set_values("clang", "gcc")
option_end()

option("cttp_shared")
  set_default(false)
  set_description("Build the libraries as shared objects, for a platform that consumes a .so.")
option_end()

option("cttp_openssl_source")
  set_default(false)
  set_description("Build the Android OpenSSL package from the official tarball instead of the pinned prebuilt archive.")
option_end()

if not is_plat("android") then
  set_toolchains(get_config("cttp_toolchain"))
end

local kind = get_config("cttp_shared") == true and "shared" or "static"

add_moduledirs("plugins")
add_plugindirs("plugins")
add_repositories("cttp .", {rootdir = os.scriptdir()})

local openssl = os.getenv("CTTP_OPENSSL")
local use_openssl_package = is_plat("android") and not openssl
if use_openssl_package then
  add_requires("cttp_openssl 3.5.3", {configs = {from_source = get_config("cttp_openssl_source") == true}})
end

rule("cttp.version")
  on_load(function (target)
    local text = io.readfile("include/cttp/core.h") or ""
    local major = text:match("#define%s+CTTP_VERSION_MAJOR%s+(%d+)")
    local minor = text:match("#define%s+CTTP_VERSION_MINOR%s+(%d+)")
    local patch = text:match("#define%s+CTTP_VERSION_PATCH%s+(%d+)")
    if not (major and minor and patch) then
      raise("include/cttp/core.h declares no CTTP_VERSION_* triple, so the build has no version")
    end
    local version = major .. "." .. minor .. "." .. patch
    target:set("version", version)
    if target:is_shared() then
      target:extraconf_set("version", version, "soname", true)
    end
  end)

rule("cttp.warnings")
  on_config(function (target)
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

target("cttp")
  set_kind(kind)
  add_rules("cttp.version", "cttp.warnings")
  add_includedirs("include", {public = true})
  add_headerfiles("include/(cttp/*.h)")
  add_files("src/core/*.c", "src/h2/*.c", "src/net/net_common.c", "src/server/*.c", "src/client/*.c")
  if kind == "shared" and not is_plat("windows", "macosx") then
    add_ldflags("-Wl,--exclude-libs,ALL", {force = true})
  end
  if kind == "shared" and is_plat("windows") then
    add_defines("CTTP_EXPORT_CTTP")
  end
  if is_plat("android") then
    add_ldflags("-Wl,-z,max-page-size=16384", "-Wl,-z,common-page-size=16384", {force = true})
  end
  if is_plat("windows") then
    add_files("src/net/net_winsock.c")
    add_syslinks("ws2_32", {public = true})
  else
    add_files("src/net/net_posix.c")
  end

target("cttp_tls")
  set_kind(kind)
  add_rules("cttp.version", "cttp.warnings")
  add_includedirs("include", {public = true})
  add_files("src/tls/*.c")
  add_deps("cttp")
  if kind == "shared" and is_plat("windows") then
    add_defines("CTTP_EXPORT_TLS")
  end
  if kind == "shared" and not is_plat("windows", "macosx") then
    add_ldflags("-Wl,--exclude-libs,ALL", {force = true})
  end
  if is_plat("android") then
    add_ldflags("-Wl,-z,max-page-size=16384", "-Wl,-z,common-page-size=16384", {force = true})
  end
  if is_plat("windows") then
    on_load(function (target)
      if not openssl then
        raise("CTTP_OPENSSL is not set: point it at an OpenSSL prefix, for example\n"
          .. "  setx CTTP_OPENSSL C:/OpenSSL-Win64\n"
          .. "then open a new shell so xmake sees the variable.")
      end
    end)
    add_includedirs((openssl or "") .. "/include", {public = true})
    add_linkdirs((openssl or "") .. "/lib/VC/x64/MD", {public = true})
    add_links("libssl", "libcrypto", {public = true})
  elseif use_openssl_package then
    add_packages("cttp_openssl", {public = true})
  else
    if openssl then
      add_includedirs(openssl .. "/include", {public = true})
      add_linkdirs(openssl .. "/lib", {public = true})
      if os.isdir(openssl .. "/lib64") then add_linkdirs(openssl .. "/lib64", {public = true}) end
    end
    add_links("ssl", "crypto", {public = true})
  end

function cttp_binary(name, file, deps)
  target(name)
    set_kind("binary")
    add_rules("cttp.warnings")
    add_files(file)
    add_deps(deps)
    set_default(false)
end

includes("tests")
includes("examples")
includes("bench")
