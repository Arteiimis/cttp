task("fmt")
  set_category("plugin")
  set_menu {
    usage = "xmake fmt [--check]",
    description = "Format the C sources with the clang-format build this project pins.",
    options = {
      { nil, "check", "k", nil, "Report the files that would change instead of writing them." }
    }
  }
  on_run(function ()
    import("core.base.option")
    local format = import("audit.format")
    local bin, problem = format.program()
    if problem then
      raise("fmt: " .. problem)
    end
    if not bin then
      raise("fmt: no clang-format on this machine; put the build the format job of .github/workflows/ci.yml pins on CTTP_CLANG_FORMAT")
    end
    if not format.shapes(bin) then
      raise("fmt: " .. bin .. " " .. format.verdict() .. ": put that build on CTTP_CLANG_FORMAT.")
    end
    local differing = {}
    for file in os.iorunv("git", { "ls-files", "*.c", "*.h" }):gmatch("[^\r\n]+") do
      if os.iorunv(bin, { file }) ~= io.readfile(file) then
        differing[#differing + 1] = file
      end
    end
    if option.get("check") then
      for _, file in ipairs(differing) do
        print(file)
      end
      if #differing > 0 then
        raise(string.format("fmt: %d files do not match .clang-format", #differing))
      end
      print("fmt: every tracked C file matches .clang-format")
      return
    end
    for _, file in ipairs(differing) do
      os.iorunv(bin, { "-i", file })
    end
    print(string.format("fmt: %s rewrote %d files", bin, #differing))
  end)
