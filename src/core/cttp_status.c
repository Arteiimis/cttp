#include "cttp/cttp.h"

static const struct {
  unsigned code;
  cttp_str reason;
} reason_table[] = {
  {100, CTTP_LIT("Continue")},
  {101, CTTP_LIT("Switching Protocols")},
  {102, CTTP_LIT("Processing")},
  {103, CTTP_LIT("Early Hints")},
  {200, CTTP_LIT("OK")},
  {201, CTTP_LIT("Created")},
  {202, CTTP_LIT("Accepted")},
  {203, CTTP_LIT("Non-Authoritative Information")},
  {204, CTTP_LIT("No Content")},
  {205, CTTP_LIT("Reset Content")},
  {206, CTTP_LIT("Partial Content")},
  {207, CTTP_LIT("Multi-Status")},
  {208, CTTP_LIT("Already Reported")},
  {226, CTTP_LIT("IM Used")},
  {300, CTTP_LIT("Multiple Choices")},
  {301, CTTP_LIT("Moved Permanently")},
  {302, CTTP_LIT("Found")},
  {303, CTTP_LIT("See Other")},
  {304, CTTP_LIT("Not Modified")},
  {307, CTTP_LIT("Temporary Redirect")},
  {308, CTTP_LIT("Permanent Redirect")},
  {400, CTTP_LIT("Bad Request")},
  {401, CTTP_LIT("Unauthorized")},
  {402, CTTP_LIT("Payment Required")},
  {403, CTTP_LIT("Forbidden")},
  {404, CTTP_LIT("Not Found")},
  {405, CTTP_LIT("Method Not Allowed")},
  {406, CTTP_LIT("Not Acceptable")},
  {407, CTTP_LIT("Proxy Authentication Required")},
  {408, CTTP_LIT("Request Timeout")},
  {409, CTTP_LIT("Conflict")},
  {410, CTTP_LIT("Gone")},
  {411, CTTP_LIT("Length Required")},
  {412, CTTP_LIT("Precondition Failed")},
  {413, CTTP_LIT("Content Too Large")},
  {414, CTTP_LIT("URI Too Long")},
  {415, CTTP_LIT("Unsupported Media Type")},
  {416, CTTP_LIT("Range Not Satisfiable")},
  {417, CTTP_LIT("Expectation Failed")},
  {421, CTTP_LIT("Misdirected Request")},
  {422, CTTP_LIT("Unprocessable Content")},
  {425, CTTP_LIT("Too Early")},
  {426, CTTP_LIT("Upgrade Required")},
  {428, CTTP_LIT("Precondition Required")},
  {429, CTTP_LIT("Too Many Requests")},
  {431, CTTP_LIT("Request Header Fields Too Large")},
  {451, CTTP_LIT("Unavailable For Legal Reasons")},
  {500, CTTP_LIT("Internal Server Error")},
  {501, CTTP_LIT("Not Implemented")},
  {502, CTTP_LIT("Bad Gateway")},
  {503, CTTP_LIT("Service Unavailable")},
  {504, CTTP_LIT("Gateway Timeout")},
  {505, CTTP_LIT("HTTP Version Not Supported")},
  {507, CTTP_LIT("Insufficient Storage")},
  {511, CTTP_LIT("Network Authentication Required")},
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
