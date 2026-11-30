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
      memmove = true, memset = true, strlen = true
    }
    local lib = os.files("build/**/cttp.lib")[1] or os.files("build/**/libcttp.a")[1]
    if not lib then raise("cttp: build the library first") end

    local out = os.iorunv("llvm-nm", {"--undefined-only", path.absolute(lib)})
    local bad = {}
    local lines = 0
    for line in out:gmatch("[^\n]+") do
      lines = lines + 1
      local sym = line:match("^%s+U%s+(%S+)%s*$")
      if sym and not sym:startswith("cttp_") and not allowed[sym] then
        table.insert(bad, sym)
      end
    end
    if lines == 0 then raise("cttp: llvm-nm produced no output for " .. lib) end
    if #bad > 0 then raise("cttp: unexpected external symbols: " .. table.concat(bad, ", ")) end
    print(string.format("cttp: %d symbols checked, no platform symbols in %s", lines, lib))
  end)
