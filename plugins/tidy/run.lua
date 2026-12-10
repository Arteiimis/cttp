local NAMES = { "clang-tidy", "clang-tidy-23", "clang-tidy-19" }
local EXTS = { ".exe", "" }

local function path_dirs()
  local dirs = {}
  local env = os.getenv("PATH") or ""
  for dir in env:gmatch("[^" .. path.envsep() .. "]+") do
    dirs[#dirs + 1] = dir
  end
  return dirs
end

function program()
  local pinned = os.getenv("CTTP_CLANG_TIDY")
  if pinned and pinned ~= "" then
    return pinned
  end
  local dirs = path_dirs()
  for _, name in ipairs(NAMES) do
    for _, dir in ipairs(dirs) do
      for _, ext in ipairs(EXTS) do
        local candidate = path.join(dir, name .. ext)
        if os.isfile(candidate) then
          return candidate
        end
      end
    end
  end
  return nil
end

function database()
  for _, entry in ipairs({ { "build", path.join("build", "compile_commands.json") },
                           { ".", "compile_commands.json" } }) do
    if os.isfile(entry[2]) then
      return entry[1], entry[2]
    end
  end
  return nil, nil
end

function write_database()
  os.execv(os.programfile(), { "project", "-k", "compile_commands", "--outputdir=build" })
  local name = path.join("build", "compile_commands.json")
  if not os.isfile(name) then
    raise("tidy: xmake project wrote no " .. name)
  end
  return "build", name
end

function units(name)
  local text = io.readfile(name) or ""
  local root = path.translate(os.projectdir(), "/"):gsub("/$", "")
  local seen, list = {}, {}
  for raw in text:gmatch('"file"%s*:%s*"([^"]+)"') do
    local file = raw:gsub("\\\\", "/"):gsub("\\", "/")
    if file:sub(1, #root + 1) == root .. "/" then
      file = file:sub(#root + 2)
    end
    if not seen[file] then
      seen[file] = true
      list[#list + 1] = file
    end
  end
  table.sort(list)
  return list
end

function run(bin, dbdir, unit, fix, log)
  local argv = { "-p", dbdir, "--quiet", "--use-color=false" }
  if fix then
    argv[#argv + 1] = "--fix"
  end
  argv[#argv + 1] = unit
  return os.execv(bin, argv, { stdout = log, stderr = log, try = true })
end

function collect(log, report, seen)
  local text = io.readfile(log) or ""
  for row in text:gmatch("[^\r\n]+") do
    local file, line, kind, message, check =
      row:match("^(.*):(%d+):(%d+): (.-): (.*) %[([%w%._%-]+)%]$")
    if check then
      local key = file .. ":" .. line .. "|" .. check
      if not seen[key] then
        seen[key] = true
        report[#report + 1] = string.format("%s:%s: %s: %s [%s]", file, line, kind, message, check)
      end
    end
  end
end

function walk(bin, dbdir, list, fix, log, report)
  local seen = {}
  for index, unit in ipairs(list) do
    run(bin, dbdir, unit, fix, log)
    collect(log, report, seen)
    if index % 10 == 0 then
      print(string.format("tidy: %d of %d translation units", index, #list))
    end
  end
  return #report
end
