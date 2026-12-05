local scan = import("audit.scan")

local function resolve(includer, path)
  if path:find("^cttp/") then
    return "include/" .. path
  end
  local dir = includer:match("^(.*)/") or "."
  local parts = {}
  for one in (dir .. "/" .. path):gmatch("[^/]+") do
    if one == ".." then
      parts[#parts] = nil
    elseif one ~= "." then
      parts[#parts + 1] = one
    end
  end
  return table.concat(parts, "/")
end

function run(ctx)
  local headers, edges = {}, {}
  for _, file in ipairs(ctx.files) do
    if file:endswith(".h") then
      headers[file] = true
    end
  end
  for file in pairs(headers) do
    local out = {}
    for _, item in ipairs(scan.includes(ctx.lines[file])) do
      local target = resolve(file, item.path)
      if headers[target] then
        out[#out + 1] = { target = target, line = item.line }
      end
    end
    edges[file] = out
  end
  local state, reported = {}, {}
  local walk
  walk = function (file, trail)
    state[file] = "open"
    for _, edge in ipairs(edges[file]) do
      if state[edge.target] == "open" then
        local start = 1
        for index, one in ipairs(trail) do
          if one == edge.target then
            start = index
          end
        end
        local cycle, key, members = {}, {}, {}
        for index = start, #trail do
          cycle[#cycle + 1] = trail[index]
          members[#members + 1] = trail[index]
        end
        cycle[#cycle + 1] = edge.target
        table.sort(members)
        key = table.concat(members, " ")
        if not reported[key] then
          reported[key] = true
          ctx.note(file, edge.line, "include cycle: " .. table.concat(cycle, " -> "))
        end
      elseif state[edge.target] == nil then
        trail[#trail + 1] = edge.target
        walk(edge.target, trail)
        trail[#trail] = nil
      end
    end
    state[file] = "closed"
  end
  local order = {}
  for file in pairs(headers) do
    order[#order + 1] = file
  end
  table.sort(order)
  for _, file in ipairs(order) do
    if state[file] == nil then
      walk(file, { file })
    end
  end
end
