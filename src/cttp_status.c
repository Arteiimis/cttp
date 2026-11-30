#include "cttp/cttp.h"

static const struct {
  unsigned code;
  struct cttp_str reason;
} reason_table[] =
  {{100, CTTP_SLIT("Continue")},
   {101, CTTP_SLIT("Switching Protocols")},
   {102, CTTP_SLIT("Processing")},
   {103, CTTP_SLIT("Early Hints")},
   {200, CTTP_SLIT("OK")},
   {201, CTTP_SLIT("Created")},
   {202, CTTP_SLIT("Accepted")},
   {203, CTTP_SLIT("Non-Authoritative Information")},
   {204, CTTP_SLIT("No Content")},
   {205, CTTP_SLIT("Reset Content")},
   {206, CTTP_SLIT("Partial Content")},
   {207, CTTP_SLIT("Multi-Status")},
   {208, CTTP_SLIT("Already Reported")},
   {226, CTTP_SLIT("IM Used")},
   {300, CTTP_SLIT("Multiple Choices")},
   {301, CTTP_SLIT("Moved Permanently")},
   {302, CTTP_SLIT("Found")},
   {303, CTTP_SLIT("See Other")},
   {304, CTTP_SLIT("Not Modified")},
   {307, CTTP_SLIT("Temporary Redirect")},
   {308, CTTP_SLIT("Permanent Redirect")},
   {400, CTTP_SLIT("Bad Request")},
   {401, CTTP_SLIT("Unauthorized")},
   {402, CTTP_SLIT("Payment Required")},
   {403, CTTP_SLIT("Forbidden")},
   {404, CTTP_SLIT("Not Found")},
   {405, CTTP_SLIT("Method Not Allowed")},
   {406, CTTP_SLIT("Not Acceptable")},
   {407, CTTP_SLIT("Proxy Authentication Required")},
   {408, CTTP_SLIT("Request Timeout")},
   {409, CTTP_SLIT("Conflict")},
   {410, CTTP_SLIT("Gone")},
   {411, CTTP_SLIT("Length Required")},
   {412, CTTP_SLIT("Precondition Failed")},
   {413, CTTP_SLIT("Content Too Large")},
   {414, CTTP_SLIT("URI Too Long")},
   {415, CTTP_SLIT("Unsupported Media Type")},
   {416, CTTP_SLIT("Range Not Satisfiable")},
   {417, CTTP_SLIT("Expectation Failed")},
   {421, CTTP_SLIT("Misdirected Request")},
   {422, CTTP_SLIT("Unprocessable Content")},
   {425, CTTP_SLIT("Too Early")},
   {426, CTTP_SLIT("Upgrade Required")},
   {428, CTTP_SLIT("Precondition Required")},
   {429, CTTP_SLIT("Too Many Requests")},
   {431, CTTP_SLIT("Request Header Fields Too Large")},
   {451, CTTP_SLIT("Unavailable For Legal Reasons")},
   {500, CTTP_SLIT("Internal Server Error")},
   {501, CTTP_SLIT("Not Implemented")},
   {502, CTTP_SLIT("Bad Gateway")},
   {503, CTTP_SLIT("Service Unavailable")},
   {504, CTTP_SLIT("Gateway Timeout")},
   {505, CTTP_SLIT("HTTP Version Not Supported")},
   {507, CTTP_SLIT("Insufficient Storage")},
   {511, CTTP_SLIT("Network Authentication Required")}};

struct cttp_str cttp_status_reason(unsigned status) {
  for (size_t i = 0; i < sizeof(reason_table) / sizeof(reason_table[0]); i++) {
    if (reason_table[i].code == status) return reason_table[i].reason;
  }
  return CTTP_STR_EMPTY;
}

bool cttp_status_has_body(unsigned status) {
  if (status < 200) return false;
  return status != 204 && status != 304;
}
