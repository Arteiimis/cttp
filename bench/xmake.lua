option("cttp_bench_peers")
  set_default(false)
  set_description("Build the libraries the benchmarks compare against, and run them on the same bytes.")
option_end()

if get_config("cttp_bench_peers") == true then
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
