local scan = import("audit.scan")

local FORMAT = "include/cttp/.clang-format"

function run(ctx)
  local config = ctx.texts[FORMAT]
  if not config then
    ctx.fail("layout: " .. FORMAT .. " is missing, so nothing keeps the public headers out of clang-format")
  end
  if not config:find("DisableFormat:%s*true") then
    ctx.note(FORMAT, nil, "the public headers are formatted by their own rules: add DisableFormat: true")
  end
  for _, file in ipairs(ctx.files) do
    if scan.is_public(file) then
      local items = scan.constructs(ctx.lines[file])
      for index, item in ipairs(items) do
        local callable = item.kind == "function" and not item.text:find("{", 1, true)
        if callable and item.last > item.first then
          ctx.note(file, item.first, "declaration spans lines: write it on one, however long the line gets")
        end
        if index > 1 then
          local before = items[index - 1]
          local wants = item.kind == "type" or item.kind == "function" or before.kind == "type" or before.kind == "function"
          if wants and item.gap ~= 1 then
            ctx.note(file, item.head, string.format("%d blank lines above this declaration: write exactly 1", item.gap))
          end
        end
      end
    end
  end
end
