local CANARY = table.concat({
  "void f(void) {",
  "  cttp_message r = {",
  "    .head = {.status = 200, .content_type = CTTP_LIT(\"text/plain\"), .fields = extra, .field_count = sizeof extra / sizeof extra[0]},",
  "    .body = CTTP_LIT(\"ok\"),",
  "  };",
  "}",
  ""
}, "\n")

function verdict()
  return "writes a braced list the way this tree does not, so it is not the clang-format the format job pins"
end

local function executable(name)
  if os.isfile(name) then
    return name
  end
  local extensions = { "" }
  local pathext = os.getenv("PATHEXT")
  if pathext then
    extensions = {}
    for extension in pathext:gmatch("[^;]+") do
      extensions[#extensions + 1] = extension:lower()
    end
  end
  for directory in (os.getenv("PATH") or ""):gmatch("[^" .. path.envsep() .. "]+") do
    for _, extension in ipairs(extensions) do
      local candidate = path.join(directory, name .. extension)
      if os.isfile(candidate) then
        return candidate
      end
    end
  end
  return nil
end

function program()
  local override = os.getenv("CTTP_CLANG_FORMAT")
  if override and #override > 0 then
    local found = executable(override)
    if not found then
      return nil, override .. " from CTTP_CLANG_FORMAT is not a program this machine can run"
    end
    return found
  end
  return executable("clang-format")
end

function shapes(bin)
  local canary = path.join(os.projectdir(), "build", "format-canary.c")
  os.mkdir(path.directory(canary))
  io.writefile(canary, CANARY)
  local output = os.iorunv(bin, { "--style=file", canary })
  os.tryrm(canary)
  return output:find("%.head = {") ~= nil and output:find("\n%s*},") ~= nil
end

function run(ctx)
  local named = os.getenv("CTTP_CLANG_FORMAT")
  if not named or #named == 0 then
    ctx.info("audit: CTTP_CLANG_FORMAT names no clang-format, so the formatter check is skipped")
    return
  end
  local bin = executable(named)
  if not bin then
    ctx.fail("format: " .. named .. " from CTTP_CLANG_FORMAT is not a program this machine can run")
  end
  if not shapes(bin) then
    ctx.note(bin, nil, verdict() .. ": put that build on CTTP_CLANG_FORMAT, then run xmake fmt.")
  end
end
