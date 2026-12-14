package("cttp_openssl")
  set_kind("library")
  set_homepage("https://www.openssl.org/")
  set_description("OpenSSL static libraries for cttp's Android build")
  set_license("Apache-2.0")

  local VERSION = "3.5.3"
  local SOURCE_SHA256 = "c9489d2abcf943cdc8329a57092331c598a402938054dc3a22218aea8a8ec3bf"
  local PREBUILT = {
    ["arm64-v8a"] = "089a37d9cd2f227be3caa34425bd1c3e6c8f4f1e07fe45cde4ca1c985762f05e",
    ["x86_64"] = "63e61023c528f0c29db35c458e9c59ec9e281d2a95eb0e39fbf9853879cfea99",
  }
  local TARGETS = {
    ["arm64-v8a"] = "android-arm64",
    ["x86_64"] = "android-x86_64",
    ["armeabi-v7a"] = "android-arm",
    ["x86"] = "android-x86",
  }

  add_configs("from_source", {
    description = "Build from the official OpenSSL tarball instead of the pinned prebuilt archive.",
    default = false,
    type = "boolean",
  })

  on_source(function (package)
    local arch = package:arch()
    if package:config("from_source") then
      if not TARGETS[arch] then
        raise("cttp_openssl: no OpenSSL Configure target for " .. arch)
      end
      package:set("urls", "https://github.com/openssl/openssl/releases/download/openssl-$(version)/openssl-$(version).tar.gz")
      package:add("versions", VERSION, SOURCE_SHA256)
    else
      local digest = PREBUILT[arch]
      if not digest then
        raise("cttp_openssl: no pinned prebuilt for " .. arch .. "; configure with --cttp_openssl_source=y")
      end
      package:set("urls", "https://github.com/217heidai/openssl_for_android/releases/download/$(version)/OpenSSL_$(version)_" .. arch .. ".tar.gz")
      package:add("versions", VERSION, digest)
    end
  end)

  on_load(function (package)
    package:add("links", "ssl", "crypto")
  end)

  on_install(function (package)
    if package:config("from_source") then
      local prefix = package:installdir():gsub("\\", "/")
      local configs = {
        "./Configure",
        TARGETS[package:arch()],
        "no-shared",
        "no-tests",
        "no-docs",
        "--prefix=" .. prefix,
        "--openssldir=" .. prefix,
      }
      local buildenvs = import("package.tools.autoconf").buildenvs(package)
      os.vrunv("perl", configs, {envs = buildenvs})
      import("package.tools.make").build(package)
      import("package.tools.make").make(package, {"install_sw"})
    else
      os.vcp("include", package:installdir())
      os.vcp("lib", package:installdir())
    end
  end)

  on_test(function (package)
    local installdir = package:installdir()
    local header = path.join(installdir, "include", "openssl", "opensslv.h")
    assert(os.isfile(header), "cttp_openssl: include/openssl/opensslv.h is missing")
    assert(os.isfile(path.join(installdir, "lib", "libssl.a")), "cttp_openssl: lib/libssl.a is missing")
    assert(os.isfile(path.join(installdir, "lib", "libcrypto.a")), "cttp_openssl: lib/libcrypto.a is missing")
    local version = io.readfile(header)
    assert(version:find(package:version_str(), 1, true), "cttp_openssl: the headers are not OpenSSL " .. package:version_str())
    assert(package:has_cfuncs("SSL_CTX_new", {includes = "openssl/ssl.h"}), "cttp_openssl: SSL_CTX_new does not link")
  end)
