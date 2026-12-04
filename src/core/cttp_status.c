#include "cttp/cttp.h"

static const struct {
  unsigned code;
  cttp_str reason;
} reason_table[] = {
  {100, CTTP_LIT_INIT("Continue")},
  {101, CTTP_LIT_INIT("Switching Protocols")},
  {102, CTTP_LIT_INIT("Processing")},
  {103, CTTP_LIT_INIT("Early Hints")},
  {200, CTTP_LIT_INIT("OK")},
  {201, CTTP_LIT_INIT("Created")},
  {202, CTTP_LIT_INIT("Accepted")},
  {203, CTTP_LIT_INIT("Non-Authoritative Information")},
  {204, CTTP_LIT_INIT("No Content")},
  {205, CTTP_LIT_INIT("Reset Content")},
  {206, CTTP_LIT_INIT("Partial Content")},
  {207, CTTP_LIT_INIT("Multi-Status")},
  {208, CTTP_LIT_INIT("Already Reported")},
  {226, CTTP_LIT_INIT("IM Used")},
  {300, CTTP_LIT_INIT("Multiple Choices")},
  {301, CTTP_LIT_INIT("Moved Permanently")},
  {302, CTTP_LIT_INIT("Found")},
  {303, CTTP_LIT_INIT("See Other")},
  {304, CTTP_LIT_INIT("Not Modified")},
  {307, CTTP_LIT_INIT("Temporary Redirect")},
  {308, CTTP_LIT_INIT("Permanent Redirect")},
  {400, CTTP_LIT_INIT("Bad Request")},
  {401, CTTP_LIT_INIT("Unauthorized")},
  {402, CTTP_LIT_INIT("Payment Required")},
  {403, CTTP_LIT_INIT("Forbidden")},
  {404, CTTP_LIT_INIT("Not Found")},
  {405, CTTP_LIT_INIT("Method Not Allowed")},
  {406, CTTP_LIT_INIT("Not Acceptable")},
  {407, CTTP_LIT_INIT("Proxy Authentication Required")},
  {408, CTTP_LIT_INIT("Request Timeout")},
  {409, CTTP_LIT_INIT("Conflict")},
  {410, CTTP_LIT_INIT("Gone")},
  {411, CTTP_LIT_INIT("Length Required")},
  {412, CTTP_LIT_INIT("Precondition Failed")},
  {413, CTTP_LIT_INIT("Content Too Large")},
  {414, CTTP_LIT_INIT("URI Too Long")},
  {415, CTTP_LIT_INIT("Unsupported Media Type")},
  {416, CTTP_LIT_INIT("Range Not Satisfiable")},
  {417, CTTP_LIT_INIT("Expectation Failed")},
  {421, CTTP_LIT_INIT("Misdirected Request")},
  {422, CTTP_LIT_INIT("Unprocessable Content")},
  {425, CTTP_LIT_INIT("Too Early")},
  {426, CTTP_LIT_INIT("Upgrade Required")},
  {428, CTTP_LIT_INIT("Precondition Required")},
  {429, CTTP_LIT_INIT("Too Many Requests")},
  {431, CTTP_LIT_INIT("Request Header Fields Too Large")},
  {451, CTTP_LIT_INIT("Unavailable For Legal Reasons")},
  {500, CTTP_LIT_INIT("Internal Server Error")},
  {501, CTTP_LIT_INIT("Not Implemented")},
  {502, CTTP_LIT_INIT("Bad Gateway")},
  {503, CTTP_LIT_INIT("Service Unavailable")},
  {504, CTTP_LIT_INIT("Gateway Timeout")},
  {505, CTTP_LIT_INIT("HTTP Version Not Supported")},
  {507, CTTP_LIT_INIT("Insufficient Storage")},
  {511, CTTP_LIT_INIT("Network Authentication Required")},
};

cttp_str cttp_reason(unsigned status) {
  for (size_t i = 0; i < sizeof(reason_table) / sizeof(reason_table[0]); i++) {
    if (reason_table[i].code == status) return reason_table[i].reason;
  }
  return CTTP_NIL;
}

bool cttp_status_body(unsigned status) {
  if (status < 200) return false;
  return status != 204 && status != 304;
}
