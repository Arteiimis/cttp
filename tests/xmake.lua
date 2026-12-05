cttp_binary("tests", "*.c", {"cttp_tls", "cttp_server", "cttp_h2"})
target("tests")
  add_defines(
    "CTTP_TEST_CERT=\"" .. (path.join(os.projectdir(), "tests/cert.pem"):gsub("\\", "/")) .. "\"",
    "CTTP_TEST_KEY=\"" .. (path.join(os.projectdir(), "tests/key.pem"):gsub("\\", "/")) .. "\""
  )
  if is_plat("windows") then
    local prefix = os.getenv("CTTP_OPENSSL")
    if prefix then add_runenvs("PATH", prefix .. ";" .. prefix .. "/bin", {prefix = true}) end
  end
