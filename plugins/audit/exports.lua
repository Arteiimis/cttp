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

local function exported(nm, shared)
  local args = { "--defined-only", "--extern-only" }
  if shared:endswith(".so") then
    table.insert(args, "-D")
  end
  table.insert(args, path.absolute(shared))
  local names = {}
  for line in os.iorunv(nm, args):gmatch("[^\n]+") do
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
  if #ctx.shared == 0 then
    ctx.info("exports: this build has no shared archive, so no symbol table was compared")
    return
  end
  local nm = in_path("llvm-nm") or in_path("nm")
  if not nm then
    ctx.fail("audit: neither llvm-nm nor nm is on PATH, so the shared archive cannot be read")
  end
  local public = names_in(ctx, function(file)
    return scan.is_public(file)
  end)
  local any = names_in(ctx, function(file)
    return scan.is_public(file) or file:startswith("src/")
  end)

  local union = {}
  for _, shared in ipairs(ctx.shared) do
    local have = exported(nm, shared)
    local found, total = 0, 0
    for name in pairs(have) do
      union[name] = true
      total = total + 1
      if any[name] then
        found = found + 1
      elseif not BENIGN[name] and not name:startswith("__") then
        ctx.note(shared, nil, name .. " is exported and no header declares it")
      end
    end
    ctx.info(string.format("exports: %d declared entry points, %d symbols (%s)", found, total, shared))
  end
  for name in pairs(public) do
    if not union[name] then
      ctx.note("include/cttp", nil, name .. " is declared in a public header and no shared archive exports it")
    end
  end
end
