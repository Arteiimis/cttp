task("release")
  set_category("plugin")
  set_menu {
    usage = "xmake release [--notes=y]",
    description = "Check that HEAD and its tag are a release, or print the section a release body is made of.",
    options = {
      {nil, "notes", "n", nil, "Print the changelog section this version names, as a release body."}
    }
  }
  on_run(function ()
    import("core.base.option")
    local scan = import("audit.scan")
    local changelog = import("audit.changelog")

    local function git(...)
      return ((os.iorunv("git", { ... }):gsub("%s+$", "")))
    end

    local major, minor, patch = changelog.version_of(scan.lines_of(io.readfile("include/cttp/core.h") or ""))
    if not (major and minor and patch) then
      raise("release: include/cttp/core.h declares no CTTP_VERSION_* triple")
    end
    local version = major .. "." .. minor .. "." .. patch
    local data = changelog.parse(scan.lines_of(io.readfile("CHANGELOG.md") or ""))
    local section = changelog.section_of(data, version)
    if not section then
      raise("release: CHANGELOG.md has no section for " .. version .. ", so the version has no prose")
    end
    if data.sections[1] ~= section then
      raise("release: the " .. version .. " section is not the first in CHANGELOG.md")
    end

    if option.get("notes") then
      local from, to = nil, 0
      for index, line in ipairs(section.body) do
        if line:gsub("%s+$", "") ~= "" then
          if not from then
            from = index
          end
          to = index
        end
      end
      for index = from or 1, to do
        print(section.body[index])
      end
      print("")
      print("**Full changelog**: https://github.com/Arteiimis/cttp/blob/v" .. version .. "/CHANGELOG.md")
      return
    end

    local findings = {}
    local function want(condition, message)
      if not condition then
        findings[#findings + 1] = message
      end
    end

    local tag = "v" .. version
    local named = git("for-each-ref", "--format=%(refname)", "refs/tags/" .. tag)
    want(named ~= "", "there is no tag " .. tag .. ": git tag -a " .. tag .. " -m \"cttp " .. version .. "\"")

    local head = git("rev-parse", "HEAD")
    if named ~= "" then
      local commit = git("rev-parse", "--verify", "refs/tags/" .. tag .. "^{commit}")
      want(commit == head, tag .. " points at " .. commit:sub(1, 12) .. " and HEAD is " .. head:sub(1, 12) .. ": tag what you are shipping")
    end

    local branch = git("rev-parse", "--abbrev-ref", "HEAD")
    want(branch == "main", "HEAD is on " .. branch .. ", and a release is tagged on main")

    local dirty = git("status", "--porcelain")
    want(dirty == "", "the tree is not clean: commit what the tag should carry")

    local origin = git("for-each-ref", "--format=%(objectname)", "refs/remotes/origin/main")
    want(origin == head, "main is not what origin/main carries: git fetch origin, then push main before the tag")

    if #findings > 0 then
      for _, message in ipairs(findings) do
        print("release: " .. message)
      end
      raise("release: " .. #findings .. " findings, so " .. tag .. " is not a release yet")
    end

    local day = git("for-each-ref", "--format=%(taggerdate:short)", "refs/tags/" .. tag)
    print(string.format(
      "release: %s on %s, the changelog names it (%s, tag %s), the tree is clean and origin/main carries the commit",
      tag,
      head:sub(1, 12),
      section.day,
      day ~= "" and day or "?"
    ))
  end)
