-- One binary: `xmake run tests`, `--tag=tls` selects. Tests register themselves.
cttp_binary("tests", "*.c", {"cttp_tls", "cttp_server", "cttp_h2"})
target("tests")
  add_defines(
    "CTTP_TEST_CERT=\"" .. (path.join(os.projectdir(), "tests/cert.pem"):gsub("\\", "/")) .. "\"",
    "CTTP_TEST_KEY=\"" .. (path.join(os.projectdir(), "tests/key.pem"):gsub("\\", "/")) .. "\""
  )
  add_cxflags("-Wno-language-extension-token", {force = true})
  if is_plat("windows") then
    -- The TLS suite loads OpenSSL at run time; runenvs do not inherit. Nothing to
    -- do when the variable is missing: the root script refuses that build.
    local prefix = os.getenv("CTTP_OPENSSL")
    if prefix then add_runenvs("PATH", prefix .. ";" .. prefix .. "/bin", {prefix = true}) end
  end
