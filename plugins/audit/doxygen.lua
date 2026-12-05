local scan = import("audit.scan")

local TAG = {
  ["file"] = true,
  ["brief"] = true,
  ["param"] = true,
  ["return"] = true,
  ["retval"] = true,
  ["c"] = true,
  ["p"] = true,
  ["note"] = true,
  ["see"] = true,
  ["warning"] = true,
  ["deprecated"] = true,
}

local function tags_of(ctx, file, comment)
  local body = table.concat(comment.lines, "\n")
  local count = 0
  for tag in body:gmatch("@(%a+)") do
    count = count + 1
    if not TAG[tag] then
      ctx.note(file, comment.firstline, "unknown doxygen command @" .. tag)
    end
  end
  return count
end

local function shape_of(ctx, file, comment)
  local lines = comment.lines
  if #lines == 1 then
    if not comment.text:match("^/%*%*%s+%S.*%*/%s*$") then
      ctx.note(file, comment.firstline, "one-line doxygen block must read /** text */")
    end
    return
  end
  if lines[1]:gsub("^%s+", "") ~= "/**" then
    ctx.note(file, comment.firstline, "the block must open with /** alone on its line")
  end
  for number = 2, #lines - 1 do
    if not lines[number]:match("^%s*%*") then
      ctx.note(file, comment.firstline + number - 1, "every line of the block starts with a star")
      break
    end
  end
  if not lines[#lines]:match("^%s*%*/%s*$") then
    ctx.note(file, comment.lastline, "the block must close with */ alone on its line")
  end
end

local function declaration_of(lines, from, count)
  local parts = {}
  for number = from, math.min(from + count - 1, #lines) do
    parts[#parts + 1] = lines[number]
    if lines[number]:find(";", 1, true) or lines[number]:find("{", 1, true) then
      break
    end
  end
  return table.concat(parts, "\n")
end

local function names_of(text)
  local set = {}
  for word in text:gmatch("[%a_][%w_]*") do
    set[word] = true
  end
  return set
end

local function params_of(ctx, file, comment, decl)
  local body = table.concat(comment.lines, "\n")
  local names = names_of(decl)
  for name in body:gmatch("@param%s*%[?[%w_,]-%]?%s*([%a_][%w_]*)") do
    if not names[name] then
      ctx.note(file, comment.firstline, "@param " .. name .. " names nothing in the declaration")
    end
  end
end

local function leading(ctx, file, comment, lines)
  shape_of(ctx, file, comment)
  if tags_of(ctx, file, comment) == 0 then
    ctx.note(file, comment.firstline, "doxygen block without a command: add @brief, @param, @return or @file")
  end
  local next_line = lines[comment.lastline + 1]
  if next_line == nil or next_line:match("^%s*$") then
    ctx.note(file, comment.firstline, "the block must sit right above the declaration it documents")
  else
    params_of(ctx, file, comment, declaration_of(lines, comment.lastline + 1, 40))
  end
end

local function inline(ctx, file, comment)
  if not comment.prefix:find("%S") then
    ctx.note(file, comment.firstline, "/**< on a line of its own: write a /** */ block above the declaration")
  end
  if not comment.text:match("^/%*%*%<%s*%S") then
    ctx.note(file, comment.firstline, "/**< needs text before */")
  end
  tags_of(ctx, file, comment)
end

function run(ctx)
  for _, file in ipairs(ctx.files) do
    if scan.is_public(file) then
      for _, comment in ipairs(ctx.comments[file]) do
        if comment.kind == "line" then
          ctx.note(file, comment.firstline, "line comment in a public header: write /** */ or /**< */")
        elseif comment.text:sub(1, 3) ~= "/**" then
          ctx.note(file, comment.firstline, "plain block comment in a public header: /* becomes /**")
        elseif comment.text:sub(1, 4) == "/**<" then
          inline(ctx, file, comment)
        else
          leading(ctx, file, comment, ctx.lines[file])
        end
      end
    end
  end
end
