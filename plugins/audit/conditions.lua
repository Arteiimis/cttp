local scan = import("audit.scan")

local CONDITION = {
  { keyword = "if", pattern = "%f[%w_]if%s*%(" },
  { keyword = "while", pattern = "%f[%w_]while%s*%(" },
  { keyword = "for", pattern = "%f[%w_]for%s*%(" },
  { keyword = "switch", pattern = "%f[%w_]switch%s*%(" },
}

local function closed_on_line(code, from)
  local depth = 0
  for index = from, #code do
    local ch = code:sub(index, index)
    if ch == "(" then
      depth = depth + 1
    elseif ch == ")" then
      depth = depth - 1
      if depth == 0 then
        return true
      end
    end
  end
  return false
end

local function conditions_of(code)
  local found = {}
  for _, kind in ipairs(CONDITION) do
    local from = 1
    while true do
      local start, stop = code:find(kind.pattern, from)
      if not start then
        break
      end
      found[#found + 1] = { at = stop, keyword = kind.keyword }
      from = stop + 1
    end
  end
  return found
end

function run(ctx)
  for _, file in ipairs(ctx.files) do
    if file:endswith(".c") or file:endswith(".h") then
      local code = scan.code(ctx.lines[file], false)
      local continued = false
      for number, line in ipairs(code) do
        if continued or line:find("^%s*#") then
          continued = line:find("\\%s*$") ~= nil
        else
          for _, condition in ipairs(conditions_of(line)) do
            if not closed_on_line(line, condition.at) then
              ctx.note(
                file,
                number,
                condition.keyword .. " condition does not close on this line: extract a named condition"
              )
            end
          end
        end
      end
    end
  end
end
