option("cttp_compat")
  set_default(false)
  set_description("Build tests_compat: the previous release's headers against this tree.")
option_end()

if has_config("cttp_compat") then
target("tests_compat")
  set_kind("binary")
  add_rules("cttp.warnings")
  add_files("compat/*.c")
  add_deps({"cttp", "cttp_tls"})
  set_default(false)
  on_load(function (target)
    local tag = (io.readfile(path.join(os.projectdir(), "tests/compat/tag")) or ""):gsub("%s+", "")
    if tag == "" then
      raise("tests_compat: tests/compat/tag names no tag, so the previous release's headers are unknown")
    end
    target:data_set("compat_tag", tag)
    target:data_set("compat_home", path.join(os.projectdir(), "build/compat", tag))
    target:add("includedirs", path.join(target:data("compat_home"), "include"), {public = true})
  end)
  before_build(function (target)
    local tag = target:data("compat_tag")
    local home = target:data("compat_home")
    for _, header in ipairs(os.files(path.join(os.projectdir(), "include/cttp/*.h"))) do
      local name = path.filename(header)
      local into = path.join(home, "include/cttp", name)
      if not os.isfile(into) then
        local text = os.iorunv("git", {"show", tag .. ":include/cttp/" .. name})
        os.mkdir(path.directory(into))
        io.writefile(into, text)
      end
    end
  end)
end

target("tests")
  set_kind("binary")
  add_rules("cttp.warnings")
  add_files("*.c", "headers/*.c")
  if is_plat("windows") then
    add_defines("_CRT_SECURE_NO_WARNINGS")
  end
  add_deps({"cttp", "cttp_tls"})
  add_defines(
    "CTTP_TEST_CERT=\"" .. (path.join(os.projectdir(), "tests/cert.pem"):gsub("\\", "/")) .. "\"",
    "CTTP_TEST_KEY=\"" .. (path.join(os.projectdir(), "tests/key.pem"):gsub("\\", "/")) .. "\"",
    "CTTP_TEST_OTHER_CERT=\"" .. (path.join(os.projectdir(), "tests/other.pem"):gsub("\\", "/")) .. "\"",
    "CTTP_TEST_OTHER_KEY=\"" .. (path.join(os.projectdir(), "tests/other-key.pem"):gsub("\\", "/")) .. "\"",
    "CTTP_TEST_EXPIRED_CERT=\"" .. (path.join(os.projectdir(), "tests/expired.pem"):gsub("\\", "/")) .. "\"",
    "CTTP_TEST_EXPIRED_KEY=\"" .. (path.join(os.projectdir(), "tests/expired-key.pem"):gsub("\\", "/")) .. "\""
  )
  local openssl = os.getenv("CTTP_OPENSSL")
  if is_plat("windows") and openssl then
    add_runenvs("PATH", openssl .. ";" .. openssl .. "/bin", {prefix = true})
  end
  set_default(false)
