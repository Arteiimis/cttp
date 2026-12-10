task("tidy")
  set_category("plugin")
  set_menu {
    usage = "xmake tidy [--fix] [--expect=N]",
    description = "Run clang-tidy over every translation unit the compile database names.",
    options = {
      { nil, "fix", "k", nil, "Apply the fix-its clang-tidy offers, then run xmake fmt." },
      { nil, "expect", "kv", "0", "The number of findings this run must report." }
    }
  }
  on_run(function ()
    import("core.base.option")
    local tidy = import("tidy.run")
    local bin = tidy.program()
    if not bin then
      raise("tidy: no clang-tidy on this machine; put one on PATH or name it with CTTP_CLANG_TIDY")
    end
    local dbdir, dbfile = tidy.database()
    if not dbdir then
      print("tidy: no compile database in the tree, asking xmake for one")
      dbdir, dbfile = tidy.write_database()
    end
    local units = tidy.units(dbfile)
    if #units == 0 then
      raise("tidy: " .. dbfile .. " names no translation unit")
    end
    local fix = option.get("fix") and true or false
    local expect = tonumber(option.get("expect"))
    if not expect then
      raise("tidy: --expect wants a count, not " .. tostring(option.get("expect")))
    end
    print(string.format("tidy: %s over %d translation units from %s", bin, #units, dbfile))
    local report = {}
    local log = os.tmpfile()
    local count = tidy.walk(bin, dbdir, units, fix, log, report)
    os.rm(log)
    table.sort(report)
    for index = 1, math.min(count, 40) do
      print(report[index])
    end
    if count > 40 then
      print(string.format("... and %d more", count - 40))
    end
    if fix then
      print("tidy: applying .clang-format to what the fixes touched")
      os.execv(os.programfile(), { "fmt" })
    end
    if count ~= expect then
      raise(string.format("tidy: %d findings, and this gate is pinned at %d", count, expect))
    end
    print(string.format("tidy: %d translation units, %d findings, and the gate is pinned at %d",
      #units, count, expect))
  end)
