task("coverage")
  set_category("plugin")
  set_menu {
    usage = "xmake coverage [--check] [--html]",
    description = "Report test coverage per layer, and gate it when asked.",
    options = {
      {nil, "check", "k", nil, "Fail when a layer is below its floor."},
      {nil, "html", "k", nil, "Also write an HTML report to build/coverage/html."}
    }
  }
  on_run(function ()
    import("core.base.json")
    import("core.base.option")
    local check = option.get("check")
    local html = option.get("html")

    local FLOORS = {
      client = {lines = 80, branches = 55},
      core   = {lines = 95, branches = 81},
      h2     = {lines = 94, branches = 69},
      net    = {lines = 88, branches = 58},
      server = {lines = 90, branches = 67},
      tls    = {lines = 88, branches = 60},
      total  = {lines = 93, branches = 72}
    }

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

    local profdata = in_path("llvm-profdata")
    local cov = in_path("llvm-cov")
    if not profdata or not cov then
      raise("coverage: llvm-profdata and llvm-cov must be on PATH")
    end

    local config = import("core.project.config")
    config.load()
    local builddir = config.builddir()

    local bins = os.files(path.join(builddir, "**/tests.exe"))
    if #bins == 0 then bins = os.files(path.join(builddir, "**/tests")) end
    if #bins == 0 then raise("coverage: no test binary under " .. builddir .. "; build it with xmake run tests") end
    if #bins > 1 then
      table.sort(bins, function (a, b) return os.mtime(a) > os.mtime(b) end)
      print("coverage: using " .. bins[1] .. " out of " .. #bins .. " test binaries")
    end
    local bin = path.absolute(bins[1])

    local raw = os.files(path.join(builddir, "coverage/*.profraw"))
    if #raw == 0 then
      raise("coverage: no profile data; run the suite with\n"
        .. "  LLVM_PROFILE_FILE=$PWD/" .. builddir .. "/coverage/%p.profraw xmake run tests")
    end
    local merged = path.absolute(path.join(builddir, "coverage/tests.profdata"))
    local merge_args = {"merge", "-sparse"}
    for _, file in ipairs(raw) do table.insert(merge_args, path.absolute(file)) end
    table.insert(merge_args, "-o")
    table.insert(merge_args, merged)
    os.execv(profdata, merge_args)

    local text = os.iorunv(cov, {"export", bin, "-instr-profile=" .. merged})
    local data = json.decode(text)
    if not data or not data.data or not data.data[1] then
      raise("coverage: llvm-cov produced no data")
    end
    local report = data.data[1]
    if not report.files or #report.files == 0 then
      raise("coverage: llvm-cov matched no source file; is " .. bin .. " instrumented?")
    end
    if not report.functions or #report.functions == 0 then
      raise("coverage: llvm-cov reported no functions; the profile does not match the binary")
    end

    local layers = {"client", "core", "h2", "net", "server", "tls"}
    local acc = {}
    for _, name in ipairs(layers) do
      acc[name] = {lines = 0, lines_hit = 0, branches = 0, branches_hit = 0,
                   regions = 0, regions_hit = 0, functions = 0, functions_hit = 0}
    end
    acc.total = {lines = 0, lines_hit = 0, branches = 0, branches_hit = 0,
                 regions = 0, regions_hit = 0, functions = 0, functions_hit = 0}

    for _, file in ipairs(report.files) do
      local name = file.filename:gsub("\\", "/")
      local layer = nil
      for _, candidate in ipairs(layers) do
        if name:find("/src/" .. candidate .. "/", 1, true) then layer = candidate end
      end
      if layer then
        for _, target in ipairs({acc[layer], acc.total}) do
          target.lines = target.lines + file.summary.lines.count
          target.lines_hit = target.lines_hit + file.summary.lines.covered
          target.branches = target.branches + file.summary.branches.count
          target.branches_hit = target.branches_hit + file.summary.branches.covered
          target.regions = target.regions + file.summary.regions.count
          target.regions_hit = target.regions_hit + file.summary.regions.covered
          target.functions = target.functions + file.summary.functions.count
          target.functions_hit = target.functions_hit + file.summary.functions.covered
        end
      end
    end

    local function percent(hit, count)
      if count == 0 then return 100.0 end
      return 100.0 * hit / count
    end

    print("layer   lines                  branches                regions                 functions")
    for _, name in ipairs({"client", "core", "h2", "net", "server", "tls", "total"}) do
      local a = acc[name]
      print(string.format(
        "%-7s %5.1f%% (%d/%d)   %5.1f%% (%d/%d)   %5.1f%% (%d/%d)   %d/%d",
        name,
        percent(a.lines_hit, a.lines), a.lines_hit, a.lines,
        percent(a.branches_hit, a.branches), a.branches_hit, a.branches,
        percent(a.regions_hit, a.regions), a.regions_hit, a.regions,
        a.functions_hit, a.functions
      ))
    end

    local dead = {}
    for _, fn in ipairs(report.functions or {}) do
      if fn.count == 0 and fn.filenames and fn.filenames[1] then
        local name = fn.filenames[1]:gsub("\\", "/")
        if name:find("/src/", 1, true) and name:endswith(".c") then
          table.insert(dead, fn.name .. " (" .. name .. ")")
        end
      end
    end
    if #dead > 0 then
      print("never executed in src:")
      for _, name in ipairs(dead) do print("  " .. name) end
    end

    local failures = {}
    for _, name in ipairs({"client", "core", "h2", "net", "server", "tls", "total"}) do
      local a = acc[name]
      local floor = FLOORS[name]
      if a.lines == 0 then
        table.insert(failures, name .. ": no source file matched src/" .. name .. "/")
      end
      local lines = percent(a.lines_hit, a.lines)
      local branches = percent(a.branches_hit, a.branches)
      if lines + 0.05 < floor.lines then
        table.insert(failures, string.format("%s lines %.1f%% < %d%%", name, lines, floor.lines))
      end
      if branches + 0.05 < floor.branches then
        table.insert(failures, string.format("%s branches %.1f%% < %d%%",
          name, branches, floor.branches))
      end
    end
    if #dead > 0 then
      table.insert(failures, string.format("%d src functions never ran", #dead))
    end

    if #failures > 0 then
      for _, line in ipairs(failures) do print("coverage: " .. line) end
      if check then
        raise("coverage: below the floor (" .. #failures .. " failure(s))")
      end
      print("coverage: below the floor, but --check was not given")
    end

    if html then
      os.tryrm("build/coverage/html")
      os.execv(cov, {"show", bin, "-instr-profile=" .. merged,
        "-format=html", "-output-dir=" .. path.absolute(path.join(builddir, "coverage/html")), "src"})
      print("coverage: html in build/coverage/html/index.html")
    end
  end)
