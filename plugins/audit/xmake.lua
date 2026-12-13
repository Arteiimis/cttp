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
  "layout",
  "umbrella",
  "cycles",
  "api",
  "conditions",
  "format",
  "platform",
  "changelog",
}

local BUILD_CHECKS = {
  "nodeps",
  "exports",
}

local TEXTS = {
  "docs/api.md",
  "include/cttp/.clang-format",
  "CHANGELOG.md",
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
    usage = "xmake audit [--source] [--require=NAME]",
    description = "Check the tree against the constraints this plugin codifies.",
    options = {
      {nil, "source", "k", nil, "Check the tree only, without the constraints that read a built archive."},
      {nil, "require", nil, "string", "A build check that must really run: passing it is an error when the check would skip."}
    }
  }
  on_run(function ()
    import("core.base.option")
    local scan = import("audit.scan")
    local files = collect()
    if #files == 0 then
      raise("audit: no source file matched, so the globs are wrong")
    end
    local ctx = {
      files = files,
      lines = {},
      comments = {},
      artifacts = {},
      shared = {},
      findings = {},
      infos = {},
      texts = {},
      require = (not source_only) and (option.get("require") or "") or "",
    }
    ctx.required = function (name)
      return ctx.require:find(name, 1, true) ~= nil
    end
    ctx.note = function (target, line, message)
      if line then
        ctx.findings[#ctx.findings + 1] = string.format("%s:%d: %s", target, line, message)
      else
        ctx.findings[#ctx.findings + 1] = string.format("%s: %s", target, message)
      end
    end
    ctx.info = function (message)
      ctx.infos[#ctx.infos + 1] = message
    end
    ctx.fail = function (message)
      raise(message)
    end
    local source_only = option.get("source")
    if not source_only then
      local config = import("core.project.config")
      config.load()
      local builddir = config.builddir()
      local found = {}
      for _, pattern in ipairs({ "**/cttp*.lib", "**/libcttp*.a" }) do
        for _, file in ipairs(os.files(path.join(builddir, pattern))) do
          found[#found + 1] = file
        end
      end
      local shared = {}
      for _, pattern in ipairs({ "cttp*.dll", "libcttp*.so", "libcttp*.dylib" }) do
        for _, file in ipairs(os.files(path.join(builddir, "**/" .. pattern))) do
          shared[#shared + 1] = file
        end
      end
      if #found == 0 and #shared == 0 then
        raise("audit: no archive under " .. builddir .. ", so the build checks cannot run; build first, or pass --source")
      end
      ctx.artifacts = found
      ctx.shared = shared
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
    for _, path in ipairs(TEXTS) do
      if #os.files(path) > 0 then
        ctx.texts[path] = io.readfile(path)
      end
    end
    local ran = #CHECKS
    for _, name in ipairs(CHECKS) do
      import("audit." .. name).run(ctx)
    end
    if source_only then
      ctx.info("audit: skipped " .. table.concat(BUILD_CHECKS, ", ") .. " (--source)")
    else
      for _, name in ipairs(BUILD_CHECKS) do
        import("audit." .. name).run(ctx)
      end
      ran = ran + #BUILD_CHECKS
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
    for _, message in ipairs(ctx.infos) do
      print(message)
    end
    print(string.format(
      "audit: %d files, %d public headers, %d checks, no findings",
      #files,
      headers,
      ran
    ))
  end)
