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

local function core_objects()
  local names = {}
  for _, file in ipairs(os.files("src/core/*.c")) do
    names[(path.filename(file):gsub("%.c$", ""))] = true
  end
  return names
end

local function member_of(line)
  return line:match("^%s*([%w_%.%-/\\]+):%s*$") or line:match("^%s*%S+%(([^%)]+)%):%s*$")
end

local function object_of(member)
  local name = (member:match("[^/\\]+$") or member):gsub("%.obj$", ""):gsub("%.o$", "")
  return (name:gsub("%.c$", ""))
end

function run(ctx)
  local nm = in_path("llvm-nm") or in_path("nm")
  if not nm then
    ctx.fail("audit: neither llvm-nm nor nm is on PATH")
  end
  local core = core_objects()
  local read = 0
  for _, archive in ipairs(ctx.artifacts) do
    local text = os.iorunv(nm, { "--undefined-only", path.absolute(archive) })
    local objects, symbols, seen, unexpected = 0, 0, {}, {}
    local members = 0
    local inside = false
    for line in text:gmatch("[^\n]+") do
      local member = member_of(line)
      if member then
        members = members + 1
        inside = core[object_of(member)] == true
        if inside then
          objects = objects + 1
        end
      else
        local symbol = line:match("^%s+U%s+(%S+)%s*$")
        if symbol and inside then
          symbols = symbols + 1
          if not symbol:startswith("cttp_") and not ALLOWED[symbol] and not seen[symbol] then
            seen[symbol] = true
            unexpected[#unexpected + 1] = symbol
          end
        end
      end
    end
    if objects == 0 then
      if members == 0 then
        ctx.info("nodeps: " .. archive .. " has no members to read, because this build is a shared one")
      else
        ctx.info("nodeps: " .. archive .. " holds no core object, so it is not the layer this checks")
      end
    else
      read = read + 1
    end
    for _, symbol in ipairs(unexpected) do
      ctx.note(archive, nil, 'the core layer names "' .. symbol .. '", which is not the C library')
    end
    if objects > 0 and #unexpected == 0 then
      ctx.info(string.format(
        "nodeps: %d core objects, %d undefined symbols, none outside the C library (%s)",
        objects, symbols, archive
      ))
    end
  end
  if read == 0 and #ctx.shared == 0 then
    ctx.fail("audit: no archive carries a core object, so the layer this checks cannot be found")
  end
end
