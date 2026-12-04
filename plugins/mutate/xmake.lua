-- Mutation testing for the suite itself: break the source in a way a user could
-- plausibly break it, and check that some test turns red. A surviving mutation
-- is a behavior the tests do not constrain, which is a review finding, not a
-- build failure.
--
-- Run it by hand (it rewrites source files and rebuilds them):
--   xmake mutate
--
-- Each row is (file, line, old, new). The line number is checked against `old`
-- before anything is written: if the code moved, the run stops with "stale
-- mutation" instead of quietly mutating whatever now lives on that line. That is
-- the failure mode this table exists to avoid - a mutation aimed by pattern hit
-- the neighbouring branch once and reported a gap that was not there.
--
-- The tree must be clean before the run; every file is restored with git
-- checkout after each row, and again at the end.

task("mutate")
  set_category("plugin")
  set_menu {
    usage = "xmake mutate [--only=a,b]",
    description = "Mutate the source one row at a time and report which rows the suite kills.",
    options = {
      {nil, "only", "v", nil, "Run only these rows, e.g. --only=window-conn,reply-500-body."}
    }
  }
  on_run(function ()
    import("core.base.option")
    local only = option.get("only")
    local wanted = {}
    if only then
      for name in only:gmatch("[^,]+") do wanted[name] = true end
    end
    local function in_path(name)
      local exts = is_host("windows") and {".exe", ""} or {""}
      for dir in (os.getenv("PATH") or ""):gmatch(is_host("windows") and "[^;]+" or "[^:]+") do
        for _, ext in ipairs(exts) do
          local p = path.join(dir, name .. ext)
          if os.isfile(p) then return p end
        end
      end
      return nil
    end

    local git = in_path("git")
    if not git then raise("mutate: git is needed to restore the tree") end
    local dirty = os.iorunv(git, {"status", "--porcelain"})
    if dirty:gsub("%s", "") ~= "" then
      raise("mutate: the working tree is not clean; commit or stash first")
    end

    -- label, file, line, old, new
    local MUTATIONS = {
      {"body-done-early", "src/core/cttp_body.c", 176, "if (dec->done) return CTTP_EDONE;", "if (dec->done) return CTTP_NEED_MORE;"},
      {"body-eof-at-eof", "src/core/cttp_body.c", 185, "return CTTP_NEED_MORE;", "return CTTP_EDONE;"},
      {"body-eof-consumed", "src/core/cttp_body.c", 187, "*consumed = len;", "*consumed = 0;"},
      {"reason-ok", "src/core/cttp_status.c", 0, "\"OK\"", "\"Ok\""},
      {"method-limit", "src/core/cttp_parse.c", 322, "method_len > 32", "method_len > 4096"},
      {"version-digit", "src/core/cttp_parse.c", 306, " || version.data[7] > '9'", ""},
      {"keep-alive", "src/core/cttp_write.c", 156, "CTTP_H_KEEP_ALIVE ?", "!CTTP_H_KEEP_ALIVE ?"},
      {"chunk-empty", "src/core/cttp_write.c", 92, "if (payload.len == 0) {", "if (payload.len == 0 && 0) {"},
      {"window-conn", "src/h2/cttp_h2_conn.c", 277, ">= 32768", ">= 32768 * 1000"},
      {"window-stream", "src/h2/cttp_h2_conn.c", 284, "initial_window / 2", "initial_window * 1000"},
      {"headers-pad", "src/h2/cttp_h2_conn.c", 619, "len -= pad;", "len -= 0;"},
      {"headers-priority", "src/h2/cttp_h2_conn.c", 623, "payload += 5;", "payload += 0;"},
      {"goaway-stream", "src/h2/cttp_h2_conn.c", 586, "f->stream_id != 0 || f->length < 8", "f->length < 8"},
      {"reply-500-body", "src/h2/cttp_h2_conn.c", 659, "\"no response\\n\"", "\"no response!\""},
      {"body-limit", "src/h2/cttp_h2_conn.c", 706, "> c->cfg.max_body", "> c->cfg.max_body * 2"},
      {"refused-stream", "src/h2/cttp_h2_conn.c", 599, "CTTP_H2_REFUSED_STREAM", "CTTP_H2_CANCEL"},
      {"trailers-rst", "src/h2/cttp_h2_conn.c", 606, "CTTP_H2_PROTOCOL_ERROR", "CTTP_H2_CANCEL"},
      {"frame-size-min", "src/h2/cttp_h2_conn.c", 536, "(uint32_t)FRAME_SIZE_MIN", "(uint32_t)0"},
      {"status-200-index", "src/h2/cttp_h2_hpack.c", 361, "return 8;", "return 9;"},
      {"status-500-index", "src/h2/cttp_h2_hpack.c", 367, "return 14;", "return 15;"},
      {"stream-id", "src/server/cttp_server.c", 302, "return s ? s->id : 0;", "return 0;"},
      {"stream-space", "src/server/cttp_server.c", 341, "return c->out_cap - c->out_len;", "return 0;"},
      {"on-close", "src/server/cttp_server.c", 799, "if (srv->cfg.handler.on_close)", "if (srv->cfg.handler.on_close && 0)"},
      {"framing-status", "src/server/cttp_server.c", 534, "? 413u : 400u", "? 400u : 400u"},
      {"head-body-limit", "src/server/cttp_server.c", 474, "> srv->cfg.max_body", "> srv->cfg.max_body * 8"},
      {"alpn-select", "src/tls/cttp_tls.c", 52, "return SSL_TLSEXT_ERR_OK;", "return SSL_TLSEXT_ERR_NOACK;"},
      {"alpn-mismatch", "src/tls/cttp_tls.c", 60, "SSL_TLSEXT_ERR_NOACK", "SSL_TLSEXT_ERR_ALERT_FATAL"},
      {"client-cert", "src/tls/cttp_tls.c", 107, " | SSL_VERIFY_FAIL_IF_NO_PEER_CERT", ""},
    }

    -- Rows that were here and cannot be: H1-versus-H2 in conn.sniff decides
    -- nothing once set (the dispatch reads h2_mode), and SSL_ERROR_ZERO_RETURN
    -- versus EPROTO from the TLS recv both close the connection, so no test can
    -- see the difference. Both are notes about the source, not about the suite.

    -- A row with line 0 is placed by a unique search; every other row is pinned.
    local function locate(file, line, old)
      local text = io.readfile(file)
      if not text then raise("mutate: cannot read " .. file) end
      if line == 0 then
        local first, last = text:find(old, 1, true)
        if not first then raise("mutate: '" .. old .. "' not found in " .. file) end
        if text:find(old, last + 1, true) then
          raise("mutate: '" .. old .. "' is not unique in " .. file)
        end
        local prefix = text:sub(1, first - 1)
        local _, newlines = prefix:gsub("\n", "")
        line = newlines + 1
      end
      local at, lineno = 0, 1
      while lineno < line do
        local nl = text:find("\n", at, true)
        if not nl then raise("mutate: " .. file .. " has no line " .. line) end
        at = nl + 1
        lineno = lineno + 1
      end
      local nl = text:find("\n", at, true)
      local stop = nl and nl - 1 or #text
      local raw = text:sub(at, stop)
      local content = raw:endswith("\r") and raw:sub(1, -2) or raw
      if not content:find(old, 1, true) then
        raise(string.format(
          "mutate: stale mutation in %s:%d (expected '%s', found '%s')",
          file, line, old, content
        ))
      end
      return text, at, stop, content
    end

    local function apply(file, line, old, new)
      local text, at, stop, content = locate(file, line, old)
      local patched = content:gsub(old:gsub("[%^%$%(%)%%%.%[%]%*%+%-%?]", "%%%0"), (new:gsub("%%", "%%%%")), 1)
      io.writefile(file, text:sub(1, at - 1) .. patched .. text:sub(stop + 1))
    end

    local xmake = os.programfile()
    local function succeeds(args)
      local ok = true
      try {
        function ()
          os.iorunv(xmake, args)
        end,
        catch {
          function (errors)
            ok = false
          end
        }
      }
      return ok
    end

    -- Every name asked for must exist, otherwise --only=mistyped runs nothing
    -- and reports zero of zero killed, which reads like success.
    if only then
      local known = {}
      for _, row in ipairs(MUTATIONS) do known[row[1]] = true end
      for name in pairs(wanted) do
        if not known[name] then raise("mutate: no mutation named '" .. name .. "'") end
      end
    end

    -- The table asks a question about a green suite. Without this, a suite that
    -- is already red (a missing OpenSSL DLL is enough) makes every row look
    -- killed.
    if not succeeds({"-y"}) then raise("mutate: the tree does not build") end
    if not succeeds({"run", "tests", "--quiet"}) then
      raise("mutate: the suite is red before any mutation; fix it first")
    end

    local survivors = {}
    local broken = {}
    local count = 0
    try {
      function ()
        for _, row in ipairs(MUTATIONS) do
          local label, file, line, old, new = row[1], row[2], row[3], row[4], row[5]
          if not only or wanted[label] then
            apply(file, line, old, new)
            local built = succeeds({"-y"})
            local noticed = built and not succeeds({"run", "tests", "--quiet"})
            os.execv(git, {"checkout", "--", file})
            count = count + 1
            if not built then
              -- A row the compiler rejects proves nothing about the suite.
              print(string.format("BROKEN    %s (does not compile)", label))
              table.insert(broken, label)
            elseif noticed then
              print(string.format("killed    %s", label))
            else
              print(string.format("SURVIVED  %s (%s:%d)", label, file, line))
              table.insert(survivors, label)
            end
          end
        end
      end,
      catch {
        function (errors)
          os.execv(git, {"checkout", "--", "."})
          raise("mutate: aborted, the tree was restored")
        end
      }
    }

    -- belt and braces: the tree must be exactly where it started
    os.execv(git, {"checkout", "--", "."})
    if #broken > 0 then
      raise("mutate: " .. #broken .. " row(s) do not compile: " .. table.concat(broken, ", "))
    end
    if #survivors > 0 then
      raise(string.format(
        "mutate: %d of %d mutations survived: %s",
        #survivors, count, table.concat(survivors, ", ")
      ))
    end
    print(string.format("mutate: %d of %d mutations killed", count, count))
  end)
