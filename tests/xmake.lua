target("tests")
  set_kind("binary")
  add_rules("cttp.warnings")
  add_files("*.c", "headers/*.c")
  add_deps({"cttp", "cttp_tls"})
  add_defines(
    "CTTP_TEST_CERT=\"" .. (path.join(os.projectdir(), "tests/cert.pem"):gsub("\\", "/")) .. "\"",
    "CTTP_TEST_KEY=\"" .. (path.join(os.projectdir(), "tests/key.pem"):gsub("\\", "/")) .. "\""
  )
  local openssl = os.getenv("CTTP_OPENSSL")
  if is_plat("windows") and openssl then
    add_runenvs("PATH", openssl .. ";" .. openssl .. "/bin", {prefix = true})
  end
  set_default(false)
