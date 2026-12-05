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
  local head = trimmed(text):gsub("^%[%[[%w_]+%]%]%s*", "")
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

local SHIM = {
  ["include/cttp/cttp_port.h"] = true,
}

local ARCHIVE = {
  cttp = true,
  cttp_net = true,
  cttp_h2 = true,
  cttp_tls = true,
  cttp_server = true,
}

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
    if scan.is_public(file) and not SHIM[file] then
      local layer = file:gsub("^include/", "")
      if not text:find(layer, 1, true) then
        ctx.note(file, nil, "the layer table does not name " .. layer)
      end
    end
  end
end
