local SCHEMA = 1

local function quote(text)
  return '"' .. tostring(text):gsub('\\', '\\\\'):gsub('"', '\\"') .. '"'
end

local function number(value, digits)
  return string.format("%." .. digits .. "f", value or 0)
end

local function notes_of(result)
  local parts = {}
  for _, note in ipairs(result.notes or {}) do
    parts[#parts + 1] = string.format(
      '{"name": %s, "value": %s, "checked": %s, "expect": %s, "failed": %s}',
      quote(note.name),
      number(note.value, 4),
      note.checked and "true" or "false",
      number(note.expect, 4),
      note.failed and "true" or "false"
    )
  end
  return table.concat(parts, ", ")
end

local function result_line(result, comma)
  return string.format(
    '    {"impl": %s, "name": %s, "kind": %s, "tags": %s, "unit": %s, "median": %s, '
      .. '"min": %s, "max": %s, "ops": %d, "bytes": %d, "failed": %s, "notes": [%s]}%s',
    quote(result.impl),
    quote(result.name),
    quote(result.kind),
    quote(result.tags),
    quote(result.unit),
    number(result.median, 3),
    number(result.min, 3),
    number(result.max, 3),
    math.floor(result.ops or 0),
    math.floor(result.bytes or 0),
    result.failed and "true" or "false",
    notes_of(result),
    comma and "," or ""
  )
end

function encode(run, results)
  local lines = {"{", string.format('  "schema": %d,', run.schema or SCHEMA)}
  lines[#lines + 1] = string.format(
    '  "build": {"mode": %s, "compiler": %s},',
    quote(run.build.mode),
    quote(run.build.compiler)
  )
  lines[#lines + 1] = string.format('  "timer_ns": %s,', number(run.timer_ns, 0))
  lines[#lines + 1] = string.format('  "repeat": %d,', math.floor(run["repeat"] or 0))
  lines[#lines + 1] = '  "results": ['
  for index, result in ipairs(results) do
    lines[#lines + 1] = result_line(result, index < #results)
  end
  lines[#lines + 1] = "  ]"
  lines[#lines + 1] = "}"
  return table.concat(lines, "\n") .. "\n"
end

local function better(now, before)
  if not before then
    return true
  end
  if now.kind == "iter" then
    return now.min < before.min
  end
  return now.min > before.min
end

function merge(run, saved)
  if not saved then
    return run.results
  end
  local index = {}
  for _, result in ipairs(saved.results) do
    index[result.impl .. " | " .. result.name] = result
  end
  local merged = {}
  for _, result in ipairs(run.results) do
    local before = index[result.impl .. " | " .. result.name]
    if before and not better(result, before) then
      merged[#merged + 1] = before
    else
      merged[#merged + 1] = result
    end
    index[result.impl .. " | " .. result.name] = nil
  end
  for _, result in pairs(index) do
    merged[#merged + 1] = result
  end
  return merged
end

return {
  encode = encode,
  merge = merge,
}
