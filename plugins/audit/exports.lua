import("audit.scan")

local BENIGN = {
  _init = true,
  _fini = true,
  _edata = true,
  _end = true,
  __bss_start = true,
  __data_start = true,
  __dso_handle = true,
}

local function in_path(name)
  local windows = is_host("windows")
  local suffixes = windows and { ".exe", "" } or { "" }
  local separator = windows and "[^;]+" or "[^:]+"
  for dir in (os.getenv("PATH") or ""):gmatch(separator) do
    for _, suffix in ipairs(suffixes) do
      local candidate = path.join(dir, name .. suffix)
      if os.isfile(candidate) then
        return candidate
      end
    end
  end
  return nil
end

local function names_in(ctx, keep)
  local names = {}
  for _, file in ipairs(ctx.files) do
    if file:endswith(".h") and keep(file) then
      for _, item in ipairs(scan.constructs(ctx.lines[file])) do
        if item.kind == "function" then
          local name = item.text:match("([%a_][%w_]*)%s*%(")
          if name then
            names[name] = true
          end
        end
      end
    end
  end
  return names
end

local function reader_for(file)
  if file:endswith(".dll") then
    return in_path("llvm-readobj")
  end
  return in_path("llvm-nm") or in_path("nm")
end

local function symbols(reader, file, dynamic)
  local names = {}
  local text
  if file:endswith(".dll") then
    text = os.iorunv(reader, { "--coff-exports", path.absolute(file) })
    for name in text:gmatch("\n%s+Name: ([%a_][%w_]*)") do
      names[name] = true
    end
    return names
  end
  local args = { "--defined-only", "--extern-only" }
  if dynamic and file:endswith(".so") then
    table.insert(args, "-D")
  end
  table.insert(args, path.absolute(file))
  for line in os.iorunv(reader, args):gmatch("[^\n]+") do
    local name = line:match("%s([%a_][%w_]*)$")
    if name then
      if name:startswith("_cttp_") then
        name = name:sub(2)
      end
      names[name] = true
    end
  end
  return names
end

function run(ctx)
  if ctx.required("exports") and #ctx.shared == 0 then
    ctx.fail("audit: --require=exports asks for the shared symbol table, and this build has no shared archive")
  end
  local sources = {}
  for _, shared in ipairs(ctx.shared) do
    sources[#sources + 1] = { file = shared, dynamic = true }
  end
  for _, archive in ipairs(ctx.artifacts) do
    sources[#sources + 1] = { file = archive, dynamic = false }
  end
  if #sources == 0 then
    ctx.info("exports: this build has no archive to read, so no symbol table was compared")
    return
  end
  local public = names_in(ctx, function(file)
    return scan.is_public(file)
  end)
  local any = names_in(ctx, function(file)
    return scan.is_public(file) or (file:startswith("src/") and file:endswith(".h"))
  end)

  local function ours(raw)
    if any[raw] then
      return raw
    end
    local bare = raw:match("^_(.+)$")
    if bare and any[bare] then
      return bare
    end
    return nil
  end

  local union = {}
  local unread = 0
  for _, one in ipairs(sources) do
    local reader = reader_for(one.file)
    if reader then
      local have = symbols(reader, one.file, one.dynamic)
      local declared, total = 0, 0
      for raw in pairs(have) do
        union[raw] = true
        total = total + 1
        local name = ours(raw)
        if name then
          union[name] = true
          declared = declared + 1
        elseif one.dynamic and not BENIGN[raw] and not raw:startswith("__") then
          ctx.note(one.file, nil, raw .. " is exported and no header declares it")
        end
      end
      ctx.info(string.format("exports: %d declared names, %d symbols (%s)", declared, total, one.file))
    else
      unread = unread + 1
      ctx.info("exports: no tool on PATH reads the symbols of " .. one.file)
    end
  end
  if unread > 0 and ctx.required("exports") then
    ctx.fail("audit: --require=exports asks for symbol tables this machine cannot read")
  end
  for name in pairs(public) do
    if not union[name] then
      ctx.note("include/cttp", nil, name .. " is declared in a public header and no archive carries it")
    end
  end
end
