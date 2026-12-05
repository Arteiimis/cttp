local scan = import("audit.scan")

local ENTRY = "include/cttp/cttp.h"
local CORE = "cttp/core.h"

function run(ctx)
  local lines = ctx.lines[ENTRY]
  if not lines then
    ctx.fail("umbrella: " .. ENTRY .. " is missing, so there is no single entry point")
  end
  local included, seen = {}, {}
  for _, item in ipairs(scan.includes(lines)) do
    if seen[item.path] then
      ctx.note(ENTRY, item.line, item.path .. " is included twice")
    else
      seen[item.path] = true
      included[#included + 1] = item.path
    end
  end
  if #included > 0 and included[1] ~= CORE then
    ctx.note(ENTRY, nil, CORE .. " comes first: every layer header needs it")
  end
  for _, path in ipairs(included) do
    if not scan.is_public("include/" .. path) then
      ctx.note(ENTRY, nil, path .. " is not a public header")
    end
  end
  for _, file in ipairs(ctx.files) do
    if scan.is_layer(file) and file ~= ENTRY then
      local wanted = file:gsub("^include/", "")
      if not seen[wanted] then
        ctx.note(ENTRY, nil, "the entry does not include " .. wanted)
      end
    end
  end
end
