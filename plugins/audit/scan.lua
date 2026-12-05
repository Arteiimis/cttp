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
