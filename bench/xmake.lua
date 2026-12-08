option("cttp_bench_peers")
  set_default(false)
  set_description("Build the libraries the benchmarks compare against, and run them on the same bytes.")
option_end()

if get_config("cttp_bench_peers") == true then
  package("picohttpparser")
    set_homepage("https://github.com/h2o/picohttpparser")
    set_description("A tiny, fast HTTP request and response parser for C")
    set_license("MIT")
    add_urls("https://github.com/h2o/picohttpparser.git")
    add_versions("2026.12.08", "dd573d8fa9264c646a400e96ce9f07dea6f156e4")
    on_install(function (package)
      io.writefile("xmake.lua", [[
        target("picohttpparser")
          set_kind("static")
          set_languages("c99")
          set_optimize("fastest")
          add_defines("NDEBUG")
          add_files("picohttpparser.c")
          add_headerfiles("picohttpparser.h")
      ]])
      import("package.tools.xmake").install(package)
    end)
  package_end()
  add_requires("llhttp v9.4.4", "nghttp2 1.71.0", "picohttpparser 2026.12.08")
end

target("bench")
  set_kind("binary")
  add_rules("cttp.warnings")
  add_includedirs(".")
  add_files("*.c")
  add_deps("cttp")
  set_default(false)
  if is_plat("windows") then
    add_defines("_CRT_SECURE_NO_WARNINGS")
  end
  if get_config("cttp_bench_peers") == true then
    add_files("peers/*.c")
    add_packages("llhttp", "nghttp2", "picohttpparser")
  end
