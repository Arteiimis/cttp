local SCAN = {
  "**.lua",
  "include/**.h",
  "src/**.c",
  "src/**.h",
  "tests/**.c",
  "tests/**.h",
  "bench/**.c",
  "examples/**.c",
}

local SKIP = {
  "^build/",
  "^%.xmake/",
  "^%.clice/",
}

local CHECKS = {
  "comments",
  "doxygen",
}

local function collect()
  local files, seen = {}, {}
  for _, pattern in ipairs(SCAN) do
    for _, file in ipairs(os.files(pattern)) do
      local key = file:gsub("\\", "/")
      local skip = false
      for _, prefix in ipairs(SKIP) do
        if key:find(prefix) then
          skip = true
        end
      end
      if not skip and not seen[key] then
        seen[key] = true
        files[#files + 1] = key
      end
    end
  end
  table.sort(files)
  return files
end

task("audit")
  set_category("plugin")
  set_menu {
    usage = "xmake audit",
    description = "Check the tree against the constraints this plugin codifies.",
    options = {}
  }
  on_run(function ()
    local scan = import("audit.scan")
    local files = collect()
    if #files == 0 then
      raise("audit: no source file matched, so the globs are wrong")
    end
    local ctx = { files = files, lines = {}, comments = {}, findings = {} }
    ctx.note = function (file, line, message)
      ctx.findings[#ctx.findings + 1] = string.format("%s:%d: %s", file, line, message)
    end
    local headers = 0
    for _, file in ipairs(files) do
      local text = io.readfile(file)
      if not text then
        raise("audit: cannot read " .. file)
      end
      if scan.is_public(file) then
        headers = headers + 1
      end
      local comments, lines = scan.comments(text, file:endswith(".lua"))
      ctx.comments[file] = comments
      ctx.lines[file] = lines
    end
    for _, name in ipairs(CHECKS) do
      import("audit." .. name).run(ctx)
    end
    if #ctx.findings > 0 then
      local shown = math.min(#ctx.findings, 40)
      for index = 1, shown do
        print(ctx.findings[index])
      end
      if #ctx.findings > shown then
        print(string.format("... and %d more", #ctx.findings - shown))
      end
      raise(string.format("audit: %d findings in %d files", #ctx.findings, #files))
    end
    print(string.format(
      "audit: %d files, %d public headers, %d checks, no findings",
      #files,
      headers,
      #CHECKS
    ))
  end)
