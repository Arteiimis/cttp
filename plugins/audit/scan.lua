local SHIM = {
  ["include/cttp/port.h"] = true,
}

function is_layer(file)
  return is_public(file) and not SHIM[file]
end

function is_public(file)
  return file:startswith("include/") and file:endswith(".h")
end

function lines_of(text)
  local lines = {}
  for line in ((text:gsub("\r\n", "\n")) .. "\n"):gmatch("([^\n]*)\n") do
    lines[#lines + 1] = line
  end
  return lines
end

function comment_at(line, lua)
  local index, length, quote = 1, #line, nil
  while index <= length do
    local ch = line:sub(index, index)
    if quote then
      if ch == "\\" then
        index = index + 2
      elseif ch == quote then
        quote = nil
        index = index + 1
      else
        index = index + 1
      end
    elseif ch == '"' or ch == "'" then
      quote = ch
      index = index + 1
    elseif lua and line:sub(index, index + 1) == "--" then
      return index, "line"
    elseif not lua and line:sub(index, index + 1) == "//" then
      return index, "line"
    elseif not lua and line:sub(index, index + 1) == "/*" then
      return index, "block"
    else
      index = index + 1
    end
  end
  return nil
end

function code(lines, lua)
  local masked, open = {}, false
  for number, line in ipairs(lines) do
    local pieces, index, length, quote = {}, 1, #line, nil
    while index <= length do
      local ch = line:sub(index, index)
      local pair = line:sub(index, index + 1)
      if open then
        if pair == "*/" then
          open = false
          pieces[#pieces + 1] = "  "
          index = index + 2
        else
          pieces[#pieces + 1] = " "
          index = index + 1
        end
      elseif quote then
        if ch == "\\" then
          pieces[#pieces + 1] = "  "
          index = index + 2
        else
          if ch == quote then
            quote = nil
          end
          pieces[#pieces + 1] = " "
          index = index + 1
        end
      elseif not lua and pair == "/*" then
        open = true
        pieces[#pieces + 1] = "  "
        index = index + 2
      elseif (not lua and pair == "//") or (lua and pair == "--") then
        pieces[#pieces + 1] = string.rep(" ", length - index + 1)
        index = length + 1
      elseif ch == '"' or ch == "'" then
        quote = ch
        pieces[#pieces + 1] = " "
        index = index + 1
      else
        pieces[#pieces + 1] = ch
        index = index + 1
      end
    end
    masked[number] = table.concat(pieces)
  end
  return masked
end

local function trimmed(text)
  return (text:gsub("^%s+", ""):gsub("%s+$", ""))
end

local function kind_of(text)
  local head = trimmed(text)
  if head == "" then
    return "comment"
  end
  head = head:gsub("^%[%[[%w_]+%]%]%s*", "")
  if head:find("^typedef%s") or head:find("^struct%s") or head:find("^enum%s") or head:find("^union%s") then
    return "type"
  end
  if head:find("^constexpr%s") or head:find("^static%s") or head:find("^extern%s") then
    return "other"
  end
  if head:find("(", 1, true) then
    return "function"
  end
  return "other"
end

local function count_of(text, pattern)
  local _, count = text:gsub(pattern, "")
  return count
end

function includes(lines)
  local found = {}
  for number, line in ipairs(lines) do
    local path = line:match('^%s*#%s*include%s*"([^"]+)"')
    if path then
      found[#found + 1] = { line = number, path = path }
    end
  end
  return found
end

function constructs(lines)
  local masked = code(lines, false)
  local found, current, depth, gap = {}, nil, 0, 0
  local function close()
    if not current then
      return
    end
    local parts, first = {}, nil
    for _, part in ipairs(current.parts) do
      parts[#parts + 1] = part.text
      if not first and part.text ~= "" then
        first = part.line
      end
    end
    current.text = table.concat(parts, " ")
    current.first = first or current.head
    current.kind = kind_of(current.text)
    found[#found + 1] = current
    current = nil
  end
  for number, line in ipairs(masked) do
    local text = trimmed(line)
    if depth == 0 and trimmed(lines[number]) == "" then
      close()
      gap = gap + 1
    elseif depth == 0 and text:find("^#") then
      gap = 0
    else
      if not current then
        current = { head = number, gap = gap, parts = {} }
      end
      current.parts[#current.parts + 1] = { line = number, text = text }
      current.last = number
      depth = depth + count_of(line, "{") - count_of(line, "}")
      if depth == 0 and (text:find(";%s*$") or text:find("}%s*$")) then
        close()
      end
      gap = 0
    end
  end
  close()
  return found
end

function comments(text, lua)
  local lines = lines_of(text)
  local found, open = {}, nil
  for number, line in ipairs(lines) do
    if open then
      open.lines[#open.lines + 1] = line
      if line:find("*/", 1, true) then
        open.lastline = number
        found[#found + 1] = open
        open = nil
      end
    else
      local at, kind = comment_at(line, lua)
      if at then
        local one = {
          kind = kind,
          firstline = number,
          lastline = number,
          prefix = line:sub(1, at - 1),
          lines = { line },
          text = line:sub(at),
        }
        if kind == "block" and not line:find("*/", at + 2, true) then
          open = one
        else
          found[#found + 1] = one
        end
      end
    end
  end
  return found, lines
end
