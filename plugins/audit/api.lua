local scan = import("audit.scan")

local DOCS = "docs/api.md"

local BUILTIN = {
  void = true,
  char = true,
  int = true,
  short = true,
  long = true,
  unsigned = true,
  signed = true,
  float = true,
  double = true,
  bool = true,
}

local function trimmed(text)
  return (text:gsub("^%s+", ""):gsub("%s+$", ""))
end

local function param_type(text)
  local list = {}
  for token in trimmed(text):gsub("%s*%*", "*"):gmatch("%S+") do
    list[#list + 1] = token
  end
  if #list >= 2 and list[#list]:find("^[%a_][%w_]*$") and not BUILTIN[list[#list]] then
    list[#list] = nil
  end
  return table.concat(list, " ")
end

local function param_types(text)
  text = trimmed(text)
  if text == "void" or text == "" then
    return {}
  end
  local out = {}
  for one in (text .. ","):gmatch("([^,]*),") do
    out[#out + 1] = param_type(one)
  end
  return out
end

local function parse(text)
  local head = trimmed(text):gsub("^%[%[[%w_]+%]%]%s*", ""):gsub("^CTTP_TLS_API%s+", ""):gsub("^CTTP_API%s+", "")
  local returns, name, params = head:match("^(.-)%s+([%a_][%w_]*)%s*%((.*)%)$")
  if not name then
    return nil
  end
  returns = trimmed(returns)
  if returns:find("[()={]") then
    return nil
  end
  return { name = name, returns = returns, params = param_types(params) }
end

local function signature(one)
  return one.returns .. " " .. one.name .. "(" .. table.concat(one.params, ", ") .. ")"
end

local function from_headers(ctx)
  local api = {}
  for _, file in ipairs(ctx.files) do
    if scan.is_public(file) then
      for _, item in ipairs(scan.constructs(ctx.lines[file])) do
        if item.kind == "function" then
          local one = parse((item.text:gsub(";%s*$", "")))
          if one then
            api[one.name] = one
          end
        end
      end
    end
  end
  return api
end

local function from_docs(text)
  local api, inside = {}, false
  for _, line in ipairs(scan.lines_of(text)) do
    local fence = trimmed(line)
    if fence == "```c" then
      inside = true
    elseif fence == "```" then
      inside = false
    elseif inside then
      local code = line:gsub("/%*.-%*/", "")
      for chunk in (code .. ";"):gmatch("([^;]*);") do
        local one = parse(chunk)
        if one then
          api[one.name] = one
        end
      end
    end
  end
  return api
end

local function names(ctx)
  local known = {}
  for _, file in ipairs(ctx.files) do
    if scan.is_public(file) then
      for token in table.concat(scan.code(ctx.lines[file], false), " "):gmatch("[%a_][%w_]*") do
        known[token] = true
      end
    end
  end
  return known
end

local ARCHIVE = {
  cttp = true,
  cttp_tls = true,
}

local WORDS = { "zero", "one", "two", "three", "four", "five", "six", "seven", "eight", "nine", "ten" }

local function masked(ctx, file)
  local lines = ctx.lines[file]
  if not lines then
    ctx.fail("api: " .. file .. " is missing, so the numbers " .. DOCS .. " states cannot be checked")
  end
  return scan.code(lines, false)
end

local function defaults_of(ctx)
  local found = {}
  for _, line in ipairs(masked(ctx, "src/server/server.c")) do
    local field, value = line:match(">cfg%.([%w_]+) = (%d+);")
    if field then
      found[field] = tonumber(value)
    end
  end
  return found
end

local function literal_of(ctx, file, pattern)
  for _, line in ipairs(masked(ctx, file)) do
    local value = line:match(pattern)
    if value then
      return tonumber(value)
    end
  end
  return nil
end

local function count_of(ctx, file, pattern)
  local count = 0
  for _, line in ipairs(masked(ctx, file)) do
    if line:find(pattern) then
      count = count + 1
    end
  end
  return count
end

local function size_of(cell)
  local number, unit = cell:match("^%s*(%d+)%s*(%a*)%s*$")
  if not number then
    return nil
  end
  if unit == "" then
    return tonumber(number)
  end
  if unit == "KiB" then
    return tonumber(number) * 1024
  end
  return nil
end

local function word_of(word)
  for index, one in ipairs(WORDS) do
    if one == word then
      return index - 1
    end
  end
  return nil
end

local function numbers(ctx, text)
  local set = defaults_of(ctx)
  local cap = literal_of(ctx, "include/cttp/net.h", "CTTP_POLL_MAX = (%d+)")
  cap = cap and cap - 1 or nil
  local batch = literal_of(ctx, "src/server/server.c", "CTTP_REPLY_BATCH = (%d+)")
  local callbacks = count_of(ctx, "include/cttp/server.h", "void %(%*on_%w+%)%(")
  local request = literal_of(ctx, "src/core/write.c", "status == (%d+)")
  local codes = {}
  for _, line in ipairs(masked(ctx, "src/server/server.c")) do
    for code in line:gmatch("%f[%d](%d%d%d)%f[%D]") do
      codes[code] = true
    end
  end
  local rows = {}
  local lines = scan.lines_of(text)
  for line = 1, #lines do
    local row = lines[line]
    local field, cell, meaning = row:match("^| `([%w_]+)` | ([^|]*) | ([^|]*) |%s*$")
    if field then
      rows[field] = true
      local said, real = size_of(cell), set[field]
      if said and real and said ~= real then
        ctx.note(DOCS, line, string.format("%s says %s, src/server/server.c sets %d", field, trimmed(cell), real))
      end
      if field == "max_conns" then
        local stated = tonumber(meaning:match("capped at (%d+)"))
        if stated and cap and stated ~= cap then
          ctx.note(DOCS, line, string.format("the cap says %d, CTTP_POLL_MAX - 1 is %d", stated, cap))
        end
      end
      if field == "handler" then
        local stated = word_of(meaning:match("the (%a+) callbacks") or "")
        if stated and callbacks > 0 and stated ~= callbacks then
          ctx.note(DOCS, line, string.format("%d callbacks are documented, cttp_handler holds %d", stated, callbacks))
        end
      end
    end
    local stated = tonumber(row:match("batches of up to (%d+) per"))
    if stated and batch and stated ~= batch then
      ctx.note(DOCS, line, string.format("the reply batch is %d, CTTP_REPLY_BATCH is %d", stated, batch))
    end
    local zero = row:match("`status` at (%d+)")
    if zero and request and tonumber(zero) ~= request then
      ctx.note(DOCS, line, string.format("a request is written at status %s, src/core/write.c asks for status %d", zero, request))
    end
    for code in row:gmatch("`([45]%d%d)`") do
      if not codes[code] then
        ctx.note(DOCS, line, code .. " is stated here, and src/server/server.c never answers it")
      end
    end
  end
  for field in pairs(set) do
    if not rows[field] then
      ctx.note(DOCS, nil, field .. " has a default, and the cttp_server_config table does not carry it")
    end
  end
end

function run(ctx)
  local text = ctx.texts[DOCS]
  if not text then
    ctx.fail("api: " .. DOCS .. " is missing, so nothing checks that it still describes the headers")
  end
  local code = from_headers(ctx)
  for name, one in pairs(from_docs(text)) do
    local real = code[name]
    if not real then
      ctx.note(DOCS, nil, name .. " is not declared in a public header")
    elseif signature(real) ~= signature(one) then
      ctx.note(DOCS, nil, string.format("%s: docs say %s, the header says %s", name, signature(one), signature(real)))
    end
  end
  local known = names(ctx)
  local seen = {}
  for span in text:gmatch("`([^`\n]+)`") do
    for name, tail in span:gmatch("(cttp_[%w_]+)([/%.]?)") do
      if tail == "" and not seen[name] and not ARCHIVE[name] then
        seen[name] = true
        if not known[name] then
          ctx.note(DOCS, nil, name .. " is mentioned but no public header declares it")
        end
      end
    end
    for name in span:gmatch("(CTTP_[%u][%w_]*)") do
      if not seen[name] then
        seen[name] = true
        if not known[name] then
          ctx.note(DOCS, nil, name .. " is mentioned but no public header declares it")
        end
      end
    end
  end
  for _, file in ipairs(ctx.files) do
    if scan.is_layer(file) then
      local layer = file:gsub("^include/", "")
      if not text:find(layer, 1, true) then
        ctx.note(file, nil, "the layer table does not name " .. layer)
      end
    end
  end
  numbers(ctx, text)
end
