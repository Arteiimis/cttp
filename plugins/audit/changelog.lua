local scan = import("audit.scan")

local FILE = "CHANGELOG.md"
local HEADER = "include/cttp/core.h"
local ORDER = { "Added", "Changed", "Deprecated", "Removed", "Fixed", "Security" }
local GROUPS = {}
for _, name in ipairs(ORDER) do
  GROUPS[name] = true
end
local FORMAT = {
  "keepachangelog.com/en/1.1.0/",
  "semver.org/spec/v2.0.0.html",
}
local REPO = "https://github.com/Arteiimis/cttp/"
local DAYS = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 }

local function trimmed(text)
  return (text:gsub("^%s+", ""):gsub("%s+$", ""))
end

local function number(text)
  if #text > 1 and text:sub(1, 1) == "0" then
    return nil
  end
  return tonumber(text)
end

local function semver(text)
  local major, minor, patch = text:match("^(%d+)%.(%d+)%.(%d+)$")
  if not major then
    return nil
  end
  local one = { major = number(major), minor = number(minor), patch = number(patch), text = text }
  if not (one.major and one.minor and one.patch) then
    return nil
  end
  return one
end

local function below(a, b)
  if a.major ~= b.major then
    return a.major < b.major
  end
  if a.minor ~= b.minor then
    return a.minor < b.minor
  end
  return a.patch < b.patch
end

local function leap(year)
  return year % 4 == 0 and (year % 100 ~= 0 or year % 400 == 0)
end

local function date(text)
  local year, month, day = text:match("^(%d%d%d%d)%-(%d%d)%-(%d%d)$")
  if not year then
    return nil
  end
  year, month, day = tonumber(year), tonumber(month), tonumber(day)
  if month < 1 or month > 12 then
    return nil
  end
  local last = DAYS[month]
  if month == 2 and leap(year) then
    last = 29
  end
  if day < 1 or day > last then
    return nil
  end
  return text
end

function version_of(lines)
  local text = table.concat(lines or {}, "\n")
  local major = text:match("#define%s+CTTP_VERSION_MAJOR%s+(%d+)")
  local minor = text:match("#define%s+CTTP_VERSION_MINOR%s+(%d+)")
  local patch = text:match("#define%s+CTTP_VERSION_PATCH%s+(%d+)")
  local string = text:match('#define%s+CTTP_VERSION_STRING%s+"([^"]*)"')
  return major, minor, patch, string
end

function parse(lines)
  local data = { sections = {}, refs = {}, preamble = {} }
  local current = nil
  for index, line in ipairs(lines) do
    local hashes, rest = line:match("^(#+)%s+(.+)$")
    if hashes and #hashes == 2 then
      local version, day = rest:match("^%[([^%]]+)%] %- (%S+)$")
      current = { line = index, heading = rest, version = version and semver(version) or nil, day = version and date(day) or nil, rows = {}, body = {} }
      data.sections[#data.sections + 1] = current
    elseif hashes and #hashes == 1 then
      data.title = { line = index, text = rest }
      current = nil
    elseif hashes and #hashes >= 4 then
      if current then
        current.rows[#current.rows + 1] = { kind = "deep", line = index }
        current.body[#current.body + 1] = line
      end
    else
      local label, url = line:match("^%[([^%]]+)%]:%s*(%S+)%s*$")
      if label then
        data.refs[label] = { url = url, line = index }
      elseif current then
        local group = line:match("^###%s+(.+)$")
        if group then
          current.rows[#current.rows + 1] = { kind = "group", name = trimmed(group), line = index }
        elseif line:match("^%-%s+%S") then
          current.rows[#current.rows + 1] = { kind = "entry", line = index }
        elseif trimmed(line) == "" then
          current.rows[#current.rows + 1] = { kind = "blank", line = index }
        else
          current.rows[#current.rows + 1] = { kind = "prose", line = index }
        end
        current.body[#current.body + 1] = line
      else
        data.preamble[#data.preamble + 1] = { line = index, text = line }
      end
    end
  end
  return data
end

function section_of(data, version)
  for _, section in ipairs(data.sections) do
    if section.version and section.version.text == version then
      return section
    end
  end
  return nil
end

local function groups_of(ctx, section)
  local group, entries, count = nil, 0, 0
  local function close()
    if group and entries == 0 then
      ctx.note(FILE, group.line, "the " .. group.name .. " group has no entry")
    end
  end
  for _, row in ipairs(section.rows) do
    if row.kind == "group" then
      close()
      group, entries = row, 0
      count = count + 1
      if not GROUPS[row.name] then
        ctx.note(FILE, row.line, "unknown group " .. row.name .. ": a section holds " .. table.concat(ORDER, ", "))
      end
    elseif row.kind == "entry" then
      if not group then
        ctx.note(FILE, row.line, "an entry before the first group: open a section with ### Added and the like")
      else
        entries = entries + 1
      end
    elseif row.kind == "deep" then
      ctx.note(FILE, row.line, "nothing nests below a group: one line per entry")
    elseif row.kind == "prose" then
      ctx.note(FILE, row.line, "prose inside a section: fold it into an entry, or move it above the first heading")
    end
  end
  close()
  if count == 0 then
    ctx.note(FILE, section.line, "the section has no group: it is empty")
  end
end

function run(ctx)
  local header = ctx.lines[HEADER]
  if not header then
    ctx.fail("changelog: " .. HEADER .. " is missing, so nothing declares the version")
  end
  local major, minor, patch, string = version_of(header)
  if not (major and minor and patch and string) then
    ctx.note(HEADER, nil, "CTTP_VERSION_MAJOR, _MINOR, _PATCH and _STRING are the version, and one of them is missing")
    return
  end
  local declared = semver(major .. "." .. minor .. "." .. patch)
  if not declared then
    ctx.note(HEADER, nil, "a version component carries a leading zero: " .. major .. "." .. minor .. "." .. patch)
    return
  end
  if string ~= declared.text then
    ctx.note(HEADER, nil, "CTTP_VERSION_STRING is \"" .. string .. "\" and the three numbers spell \"" .. declared.text .. "\"")
  end
  local text = ctx.texts[FILE]
  if not text then
    ctx.fail("changelog: " .. FILE .. " is missing, so no release has a name")
  end
  local lines = scan.lines_of(text)
  for _, format in ipairs(FORMAT) do
    if not text:find(format, 1, true) then
      ctx.note(FILE, nil, "the file must say it follows " .. format)
    end
  end
  local data = parse(lines)
  if not data.title or trimmed(data.title.text) ~= "Changelog" then
    ctx.note(FILE, 1, "the file opens with # Changelog, and the paragraph under it names the format and the versioning")
  end
  if #data.sections == 0 then
    ctx.note(FILE, nil, "no ## [version] - date section: add one for " .. declared.text .. " in the same commit that bumps the version")
    return
  end
  local named = {}
  for index, section in ipairs(data.sections) do
    if not section.version then
      ctx.note(FILE, section.line, "a section heading reads ## [x.y.z] - YYYY-MM-DD, and this one is \"" .. section.heading .. "\"")
    elseif not section.day then
      ctx.note(FILE, section.line, "the date reads YYYY-MM-DD and is a day the calendar has")
    else
      named[#named + 1] = { version = section.version, day = section.day, line = section.line, section = section }
      groups_of(ctx, section)
      if index == 1 and section.version.text ~= declared.text then
        ctx.note(FILE, section.line, "the first section names the version " .. HEADER .. " declares, and that is " .. declared.text)
      end
    end
  end
  for index = 2, #named do
    local newer, older = named[index - 1], named[index]
    if not below(older.version, newer.version) then
      ctx.note(FILE, older.line, "the sections run newest first, and " .. older.version.text .. " is not below " .. newer.version.text)
    end
    if older.day > newer.day then
      ctx.note(FILE, older.line, "the dates run newest first, and " .. older.day .. " is later than " .. newer.day)
    end
  end
  for index, one in ipairs(named) do
    local wanted
    if named[index + 1] then
      wanted = REPO .. "compare/v" .. named[index + 1].version.text .. "...v" .. one.version.text
    else
      wanted = REPO .. "releases/tag/v" .. one.version.text
    end
    local ref = data.refs[one.version.text]
    if not ref then
      ctx.note(FILE, one.line, "no link definition at the bottom: [" .. one.version.text .. "]: " .. wanted)
    elseif ref.url ~= wanted then
      ctx.note(FILE, ref.line, "the link for " .. one.version.text .. " is " .. wanted)
    end
  end
  for label, ref in pairs(data.refs) do
    if not semver(label) then
      ctx.note(FILE, ref.line, "[" .. label .. "] is not a version: this file points at versions and nothing else")
    end
  end
  for index, line in ipairs(lines) do
    if line:match("^##%s") and line:lower():find("unreleased", 1, true) then
      ctx.note(FILE, index, "no Unreleased heading: a section appears when its tag does")
    end
  end
end
