local IMPLS = {"cttp", "picohttpparser", "llhttp", "nghttp2"}

local README = {
  "request_parse request line",
  "request_parse 8 headers",
  "request_parse 31 headers",
}

local function unit_text(result)
  local unit = result.unit or (result.kind == "iter" and "ns/op" or "ops/s")
  if unit == "ns/op" then
    return unit
  end
  if unit == "ops/s" then
    return "req/s"
  end
  return unit
end

local function cell(result)
  local unit = unit_text(result)
  if unit == "ns/op" then
    return string.format("%.1f ns", result.median)
  end
  if result.median >= 10000 then
    return string.format("%.0f k%s", result.median / 1000, unit)
  end
  return string.format("%.0f %s", result.median, unit)
end

local function label(result)
  if result.kind == "iter" and result.ops and result.ops > 0 then
    local bytes = math.floor(result.bytes / result.ops + 0.5)
    if bytes > 0 then
      return string.format("%s (%d B)", result.name, bytes)
    end
  end
  return result.name
end

local function render(results, names, impls)
  local wanted = {}
  for _, name in ipairs(names) do
    wanted[name] = true
  end
  local candidate = impls or IMPLS
  local order = {}
  for _, impl in ipairs(candidate) do
    for _, result in ipairs(results) do
      if result.impl == impl and wanted[result.name] then
        order[#order + 1] = impl
        break
      end
    end
  end
  local rows, seen = {}, {}
  for _, result in ipairs(results) do
    if wanted[result.name] and not seen[result.name] then
      seen[result.name] = true
      local values = {}
      for _, impl in ipairs(order) do
        values[impl] = nil
      end
      for _, peer in ipairs(results) do
        if peer.name == result.name then
          values[peer.impl] = cell(peer)
        end
      end
      local cells = {}
      for _, impl in ipairs(order) do
        local value = values[impl]
        cells[#cells + 1] = value or ""
      end
      rows[#rows + 1] = {label(result), cells}
    end
  end
  local lines = {}
  local head = {"bench"}
  for _, impl in ipairs(order) do
    head[#head + 1] = impl
  end
  lines[#lines + 1] = "| " .. table.concat(head, " | ") .. " |"
  local rule = {"---"}
  for _ = 1, #order do
    rule[#rule + 1] = "---:"
  end
  lines[#lines + 1] = "| " .. table.concat(rule, " | ") .. " |"
  for _, row in ipairs(rows) do
    lines[#lines + 1] = "| " .. row[1] .. " | " .. table.concat(row[2], " | ") .. " |"
  end
  return table.concat(lines, "\n")
end

function baseline_block(results)
  local names, seen = {}, {}
  for _, result in ipairs(results) do
    if not seen[result.name] then
      seen[result.name] = true
      names[#names + 1] = result.name
    end
  end
  return "<!-- bench:baseline -->\n" .. render(results, names) .. "\n<!-- bench:end -->"
end

function readme_block(results)
  return "<!-- bench:readme -->\n" .. render(results, README) .. "\n<!-- bench:end -->"
end

function readme_names()
  return README
end

function impls()
  return IMPLS
end

return {
  baseline_block = baseline_block,
  readme_block = readme_block,
  readme_names = readme_names,
  impls = impls,
}
