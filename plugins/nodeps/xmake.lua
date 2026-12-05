task("nodeps")
  set_category("plugin")
  set_menu {
    usage = "xmake nodeps",
    description = "Verify the built library references no platform symbol.",
    options = {}
  }
  on_run(function ()
    -- The C library, plus what the compiler itself injects: MSVC addresses
    -- static data through __ImageBase and hardens every frame with /GS, which
    -- are code generation, not calls into the platform.
    local allowed = {
      memchr = true, memcmp = true, memcpy = true,
      memmove = true, memset = true, strlen = true,
      ["__ImageBase"] = true,
      ["__security_cookie"] = true, ["__security_check_cookie"] = true,
      ["__GSHandlerCheck"] = true
    }
    -- Every archive in the build directory the project is configured for, not
    -- just the first, and not whatever happens to sit in build/: a tree that
    -- still holds another configuration (an instrumented debug build next to a
    -- release one) would otherwise have its verdict decided by whichever path
    -- sorts first - that was a stale debug cttp.lib referencing
    -- __llvm_profile_runtime, which turned this check red for the wrong reason.
    -- A custom build directory (-o build-msvc) has to be looked at instead of
    -- build/, or this quietly judges a tree nobody is working in.
    local config = import("core.project.config")
    config.load()
    local builddir = config.builddir()
    local libs = os.files(path.join(builddir, "**/cttp.lib"))
    if #libs == 0 then libs = os.files(path.join(builddir, "**/libcttp.a")) end
    if #libs == 0 then raise("cttp: no archive under " .. builddir .. "; build the library first") end

    -- llvm-nm keeps the MSVC and the POSIX output shapes identical; GNU nm is
    -- the fallback for a Linux box without LLVM tools installed. The lookup is
    -- by hand because the project sandbox has no find_program and no pcall.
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
