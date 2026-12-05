local scan = import("audit.scan")

local CALLS = {
  "getaddrinfo",
  "freeaddrinfo",
  "socket",
  "bind",
  "listen",
  "accept",
  "connect",
  "sendto",
  "recvfrom",
  "sendmsg",
  "recvmsg",
  "send",
  "recv",
  "getsockname",
  "getpeername",
  "setsockopt",
  "getsockopt",
  "inet_pton",
  "inet_ntop",
  "poll",
  "select",
  "fcntl",
  "closesocket",
  "ioctlsocket",
  "WSAPoll",
  "WSAStartup",
  "WSACleanup",
  "QueryPerformanceCounter",
  "clock_gettime"
}

local function calls(line, name)
  return line:find("%f[%w_]" .. name .. "%s*%(") ~= nil
end

function run(ctx)
  for _, file in ipairs(ctx.files) do
    if file:startswith("src/") and not file:startswith("src/net/") then
      local code = scan.code(ctx.lines[file], false)
      for number, line in ipairs(code) do
        for _, name in ipairs(CALLS) do
          if calls(line, name) then
            ctx.note(
              file,
              number,
              "calls " .. name .. ": the platform layer is the only code that talks to the OS, so this belongs under src/net/"
            )
          end
        end
      end
    end
  end
end
