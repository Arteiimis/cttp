task("nodeps")
  set_category("plugin")
  set_menu {
    usage = "xmake nodeps",
    description = "Verify the built library references no platform symbol.",
    options = {}
  }
  on_run(function ()
    local allowed = {
      memchr = true, memcmp = true, memcpy = true,
      memmove = true, memset = true, strlen = true,
      ["__ImageBase"] = true,
      ["__security_cookie"] = true, ["__security_check_cookie"] = true,
      ["__GSHandlerCheck"] = true
    }
    local config = import("core.project.config")
    config.load()
    local builddir = config.builddir()
    local libs = os.files(path.join(builddir, "**/cttp.lib"))
    if #libs == 0 then libs = os.files(path.join(builddir, "**/libcttp.a")) end
    if #libs == 0 then raise("cttp: no archive under " .. builddir .. "; build the library first") end

    local function in_path(name)
      local exts = is_host("windows") and {".exe", ""} or {""}
      for dir in (os.getenv("PATH") or ""):gmatch(is_host("windows") and "[^;]+" or "[^:]+") do
        for _, ext in ipairs(exts) do
          local p = path.join(dir, name .. ext)
          if os.isfile(p) then return p end
        end
      end
      return nil
    end
    local nm = in_path("llvm-nm") or in_path("nm")
    if not nm then raise("cttp: neither llvm-nm nor nm is on PATH") end
    for _, lib in ipairs(libs) do
      local out = os.iorunv(nm, {"--undefined-only", path.absolute(lib)})
      local bad, seen = {}, {}
      local lines = 0
      for line in out:gmatch("[^\n]+") do
        lines = lines + 1
        local sym = line:match("^%s+U%s+(%S+)%s*$")
        if sym and not sym:startswith("cttp_") and not allowed[sym] and not seen[sym] then
          seen[sym] = true
          table.insert(bad, sym)
        end
      end
      if lines == 0 then raise("cttp: " .. nm .. " produced no output for " .. lib) end
      if #bad > 0 then
        raise("cttp: unexpected external symbols in " .. lib .. ": " .. table.concat(bad, ", "))
      end
      print(string.format("cttp: %d symbols checked, no platform symbols in %s", lines, lib))
    end
  end)
