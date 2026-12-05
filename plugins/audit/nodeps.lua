local ALLOWED = {
  memchr = true,
  memcmp = true,
  memcpy = true,
  memmove = true,
  memset = true,
  strlen = true,
  ["__ImageBase"] = true,
  ["__security_cookie"] = true,
  ["__security_check_cookie"] = true,
  ["__GSHandlerCheck"] = true,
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

function run(ctx)
  local nm = in_path("llvm-nm") or in_path("nm")
  if not nm then
    ctx.fail("audit: neither llvm-nm nor nm is on PATH")
  end
  for _, archive in ipairs(ctx.artifacts) do
    local text = os.iorunv(nm, { "--undefined-only", path.absolute(archive) })
    local lines, seen, unexpected = 0, {}, {}
    for line in text:gmatch("[^\n]+") do
      lines = lines + 1
      local symbol = line:match("^%s+U%s+(%S+)%s*$")
      if symbol and not symbol:startswith("cttp_") and not ALLOWED[symbol] and not seen[symbol] then
        seen[symbol] = true
        unexpected[#unexpected + 1] = symbol
      end
    end
    if lines == 0 then
      ctx.fail("audit: " .. nm .. " produced no output for " .. archive)
    end
    for _, symbol in ipairs(unexpected) do
      ctx.note(archive, nil, 'unexpected platform symbol "' .. symbol .. '"')
    end
    if #unexpected == 0 then
      ctx.info(string.format("nodeps: %d undefined symbols in %s, none outside the C library", lines, archive))
    end
  end
end
