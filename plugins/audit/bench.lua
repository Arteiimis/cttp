local render = import("bench.render")
local json = import("core.base.json")

local function flat(text)
  return (text:gsub("\r\n", "\n"))
end

local BLOCKS = {
  {name = "bench/BASELINE.md", kind = "baseline"},
  {name = "README.md", kind = "readme"},
}

function run(ctx)
  local base = path.join(os.projectdir(), "bench", "baseline.json")
  if not os.isfile(base) then
    for _, block in ipairs(BLOCKS) do
      ctx.note(block.name, nil, "bench/baseline.json is missing, so this table has nothing to agree with")
    end
    return
  end
  local saved = json.loadfile(base)
  if type(saved) ~= "table" or type(saved.results) ~= "table" then
    ctx.note("bench/baseline.json", nil, "carries no results array")
    return
  end
  if saved.build and saved.build.mode ~= "release" then
    ctx.note(
      "bench/baseline.json",
      nil,
      "was recorded from a " .. tostring(saved.build.mode) .. " build; configure with `xmake f -m release`"
    )
  end
  for _, block in ipairs(BLOCKS) do
    local text = io.readfile(path.join(os.projectdir(), block.name))
    if not text then
      ctx.note(block.name, nil, "cannot be read")
    else
      local rendered = block.kind == "baseline" and render.baseline_block(saved.results)
        or render.readme_block(saved.results)
      if not flat(text):find(flat(rendered), 1, true) then
        ctx.note(block.name, nil, "the benchmark table does not match bench/baseline.json; run `xmake bench --markdown`")
      end
    end
  end
end
