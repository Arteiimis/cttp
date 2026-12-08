task("bench")
  set_category("plugin")
  set_menu {
    usage = "xmake bench [--check] [--update] [--markdown] [--peers] [--tolerance=N]",
    description = "Run the benchmarks, compare them with bench/baseline.json, and print the tables.",
    options = {
      {nil, "check", "k", nil, "Fail when a benchmark is this much slower than the baseline."},
      {nil, "update", "k", nil, "Lower bench/baseline.json to whatever this run measured better."},
      {nil, "markdown", "k", nil, "Print the two blocks that bench/BASELINE.md and README.md carry."},
      {nil, "peers", "k", nil, "Run the other implementations too, which need --cttp_bench_peers=y."},
      {nil, "tolerance", "kv", "0.15", "How much slower than the baseline a benchmark may be."},
      {nil, "ignore", "kv", nil, "Rows whose name contains one of these, comma separated, that --check leaves out."}
    }
  }
  on_run(function ()
    import("core.base.json")
    import("core.base.option")
    import("bench.record")
    import("bench.render")

    local config = import("core.project.config")
    config.load()
    local builddir = config.builddir()

    local bins = os.files(path.join(builddir, "**/bench.exe"))
    if #bins == 0 then
      bins = os.files(path.join(builddir, "**/bench"))
    end
    if #bins == 0 then
      raise("bench: no bench binary under " .. builddir .. "; build it with `xmake -y bench`")
    end
    local bin = path.absolute(bins[1])
    local outdir = path.absolute(builddir)
    local jsonfile = path.join(outdir, "bench.json")
    if os.isfile(jsonfile) then
      os.rm(jsonfile)
    end

    local args = {"--json=" .. jsonfile}
    if option.get("peers") then
      args[#args + 1] = "--peers"
    end
    local code = os.execv(bin, args, {try = true})
    if type(code) == "number" and code ~= 0 then
      raise("bench: the run exited with " .. code .. "; a deterministic check failed, see the lines above")
    end
    if not os.isfile(jsonfile) then
      raise("bench: the run wrote no JSON at " .. jsonfile)
    end
    local run = json.loadfile(jsonfile)
    if run.build and run.build.mode ~= "release" then
      raise("bench: this is a " .. tostring(run.build.mode) .. " build; configure with `xmake f -m release`")
    end

    local tolerance = tonumber(option.get("tolerance")) or 0.15
    local ignored = {}
    for pattern in (option.get("ignore") or ""):gmatch("[^,]+") do
      ignored[#ignored + 1] = pattern
    end
    local function is_ignored(name)
      for _, pattern in ipairs(ignored) do
        if name:find(pattern, 1, true) then
          return true
        end
      end
      return false
    end
    local path_baseline = path.join(os.projectdir(), "bench", "baseline.json")
    local saved = os.isfile(path_baseline) and json.loadfile(path_baseline) or nil

    local function key(result)
      return result.impl .. " | " .. result.name
    end

    local function worse(now, before)
      if before <= 0 then
        return 0
      end
      if now.kind == "iter" then
        return now.min / before - 1
      end
      return before / now.min - 1
    end

    local rows = {}
    local failures = {}
    local skipped = 0
    if saved then
      local index = {}
      for _, result in ipairs(saved.results) do
        index[key(result)] = result
      end
      for _, result in ipairs(run.results) do
        local before = index[key(result)]
        if before then
          local change = worse(result, before.min)
          if is_ignored(result.name) then
            skipped = skipped + 1
            rows[#rows + 1] = {result, before.min, nil, true}
          else
            rows[#rows + 1] = {result, before.min, change}
          end
          if option.get("check") and change > tolerance and not is_ignored(result.name) then
            failures[#failures + 1] = string.format(
              "%s %s: min %.2f against %.2f (+%.0f%%)",
              result.impl,
              result.name,
              result.min,
              before.min,
              change * 100
            )
          end
          index[key(result)] = nil
        else
          rows[#rows + 1] = {result, nil, nil}
        end
      end
      for name, result in pairs(index) do
        print(string.format("bench: %s was in the baseline and not in this run (%s)", name, tostring(result.impl)))
      end
    end

    print("")
    for _, row in ipairs(rows) do
      local result, before, change, skip = row[1], row[2], row[3], row[4]
      if skip then
        print(string.format(
          "%-14s %-36s min %10.2f  median %10.2f  against %10.2f  ignored",
          result.impl,
          result.name,
          result.min,
          result.median,
          before
        ))
      elseif before then
        print(string.format(
          "%-14s %-36s min %10.2f  median %10.2f  against %10.2f  %+6.1f%%",
          result.impl,
          result.name,
          result.min,
          result.median,
          before,
          change * 100
        ))
      else
        print(string.format(
          "%-14s %-36s min %10.2f  median %10.2f  new",
          result.impl,
          result.name,
          result.min,
          result.median
        ))
      end
    end

    if option.get("update") and #failures == 0 then
      if saved and not option.get("peers") then
        local present = {}
        for _, result in ipairs(run.results) do
          present[result.impl] = true
        end
        for _, result in ipairs(saved.results) do
          if not present[result.impl] then
            raise(
              "bench: --update without --peers would drop every "
                .. result.impl
                .. " row; pass --peers, or delete bench/baseline.json deliberately"
            )
          end
        end
      end
      local merged = record.merge(run, saved)
      io.writefile(path_baseline, record.encode(run, merged))
      print(string.format("bench: wrote %s, %d rows, the better of this run and the one before", path_baseline, #merged))
      saved = json.loadfile(path_baseline)
    end

    if option.get("markdown") then
      local source = saved and saved.results or run.results
      print("")
      print("bench/BASELINE.md:")
      print(render.baseline_block(source))
      print("")
      print("README.md:")
      print(render.readme_block(source))
    end
    if option.get("update") and #failures > 0 then
      print("bench: not writing bench/baseline.json, because a check failed")
    end

    if skipped > 0 then
      print(string.format("bench: %d rows were left out, because --ignore named them", skipped))
    end

    if #failures > 0 then
      for _, line in ipairs(failures) do
        print("bench: slower than the baseline: " .. line)
      end
      raise(string.format("bench: %d benchmarks are more than %.0f%% slower than the baseline", #failures, tolerance * 100))
    end
    print(string.format("bench: %d benchmarks, none more than %.0f%% slower than the baseline", #run.results, tolerance * 100))
  end)
