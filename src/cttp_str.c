#include "cttp/cttp.h"

#include <string.h>

unsigned char cttp_ascii_lower(unsigned char c) {
  return (c >= 'A' && c <= 'Z') ? (unsigned char)(c + ('a' - 'A')) : c;
}

static bool is_tchar(unsigned char c) {
  if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return true;
  switch (c) {
    case '!' :
    case '#' :
    case '$' :
    case '%' :
    case '&' :
    case '\'':
    case '*' :
    case '+' :
    case '-' :
    case '.' :
    case '^' :
    case '_' :
    case '`' :
    case '|' :
    case '~' : return true;
    default  : return false;
  }
}

bool cttp_is_field_vchar(unsigned char c) {
  return c >= 0x20 && c != 0x7F;
}

bool cttp_str_eq(struct cttp_str a, struct cttp_str b) {
  return a.len == b.len && (a.len == 0 || memcmp(a.data, b.data, a.len) == 0);
}

bool cttp_str_eq_ci(struct cttp_str a, struct cttp_str b) {
  if (a.len != b.len) return false;
  for (size_t i = 0; i < a.len; i++) {
    if (cttp_ascii_lower((unsigned char)a.data[i]) != cttp_ascii_lower((unsigned char)b.data[i]))
      return false;
  }
  return true;
}

bool cttp_str_eq_cstr(struct cttp_str a, char const* b) {
  size_t i = 0;
  for (; i < a.len; i++) {
    if (b[i] == '\0' || a.data[i] != b[i]) return false;
  }
  return b[i] == '\0';
}

struct cttp_str cttp_str_trim(struct cttp_str s) {
  size_t begin = 0;
  size_t end = s.len;
  while (begin < end && (s.data[begin] == ' ' || s.data[begin] == '\t')) begin++;
  while (end > begin && (s.data[end - 1] == ' ' || s.data[end - 1] == '\t')) end--;
  return (struct cttp_str){.data = s.data + begin, .len = end - begin};
}

bool cttp_str_is_token(struct cttp_str s) {
  if (s.len == 0) return false;
  for (size_t i = 0; i < s.len; i++) {
    if (!is_tchar((unsigned char)s.data[i])) return false;
  }
  return true;
}

enum cttp_result cttp_str_to_u64(struct cttp_str s, uint64_t* out) {
  if (s.len == 0) return CTTP_EINVAL;
  uint64_t value = 0;
  for (size_t i = 0; i < s.len; i++) {
    unsigned char c = (unsigned char)s.data[i];
    if (c < '0' || c > '9') return CTTP_EINVAL;
    unsigned digit = (unsigned)(c - '0');
    if (value > (UINT64_MAX - digit) / 10) return CTTP_EOVERFLOW;
    value = value * 10 + digit;
  }
  *out = value;
  return CTTP_OK;
}

bool cttp_token_list_has(struct cttp_str list, struct cttp_str token) {
  size_t begin = 0;
  for (size_t i = 0; i <= list.len; i++) {
    if (i == list.len || list.data[i] == ',') {
      struct cttp_str item =
        cttp_str_trim((struct cttp_str){.data = list.data + begin, .len = i - begin});
      if (item.len == token.len && cttp_str_eq_ci(item, token)) return true;
      begin = i + 1;
    }
  }
  return false;
}

struct cttp_str cttp_result_name(enum cttp_result r) {
  switch (r) {
    case CTTP_OK          : return CTTP_SLIT("CTTP_OK");
    case CTTP_NEED_MORE   : return CTTP_SLIT("CTTP_NEED_MORE");
    case CTTP_EDONE       : return CTTP_SLIT("CTTP_EDONE");
    case CTTP_EPROTO      : return CTTP_SLIT("CTTP_EPROTO");
    case CTTP_EUNSUPPORTED: return CTTP_SLIT("CTTP_EUNSUPPORTED");
    case CTTP_ELIMIT      : return CTTP_SLIT("CTTP_ELIMIT");
    case CTTP_EOVERFLOW   : return CTTP_SLIT("CTTP_EOVERFLOW");
    case CTTP_ENOSPC      : return CTTP_SLIT("CTTP_ENOSPC");
    case CTTP_EINVAL      : return CTTP_SLIT("CTTP_EINVAL");
  }
  return CTTP_SLIT("CTTP_EUNKNOWN");
}

static const struct {
  struct cttp_str name;
  enum cttp_method method;
} method_table[] =
  {{CTTP_SLIT("GET"), CTTP_M_GET},
   {CTTP_SLIT("HEAD"), CTTP_M_HEAD},
   {CTTP_SLIT("POST"), CTTP_M_POST},
   {CTTP_SLIT("PUT"), CTTP_M_PUT},
   {CTTP_SLIT("DELETE"), CTTP_M_DELETE},
   {CTTP_SLIT("CONNECT"), CTTP_M_CONNECT},
   {CTTP_SLIT("OPTIONS"), CTTP_M_OPTIONS},
   {CTTP_SLIT("TRACE"), CTTP_M_TRACE},
   {CTTP_SLIT("PATCH"), CTTP_M_PATCH}};

struct cttp_str cttp_method_name(enum cttp_method m) {
  for (size_t i = 0; i < sizeof(method_table) / sizeof(method_table[0]); i++) {
    if (method_table[i].method == m) return method_table[i].name;
  }
  return CTTP_STR_EMPTY;
}

enum cttp_method cttp_method_from_str(struct cttp_str token) {
  for (size_t i = 0; i < sizeof(method_table) / sizeof(method_table[0]); i++) {
    if (cttp_str_eq(token, method_table[i].name)) return method_table[i].method;
  }
  return CTTP_M_OTHER;
}

bool cttp_method_is_idempotent(enum cttp_method m) {
  switch (m) {
    case CTTP_M_GET    :
    case CTTP_M_HEAD   :
    case CTTP_M_PUT    :
    case CTTP_M_DELETE :
    case CTTP_M_OPTIONS:
    case CTTP_M_TRACE  : return true;
    default            : return false;
  }
}

bool cttp_method_allows_body(enum cttp_method m) {
  switch (m) {
    case CTTP_M_POST :
    case CTTP_M_PUT  :
    case CTTP_M_PATCH: return true;
    default          : return false;
  }
}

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

/* Days to y/m/d, after Howard Hinnant's civil_from_days. */
static void civil_from_days(int64_t days, int64_t* year, unsigned* month, unsigned* day) {
  int64_t z = days + 719468;
  int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  unsigned doe = (unsigned)(z - era * 146097);
  unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  int64_t y = (int64_t)yoe + era * 400;
  unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  unsigned mp = (5 * doy + 2) / 153;
  unsigned d = doy - (153 * mp + 2) / 5 + 1;
  unsigned m = mp < 10 ? mp + 3 : mp - 9;
  *year = y + (m <= 2);
  *month = m;
  *day = d;
}

static char const weekday_names[7][4] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};

static char const month_names[12][4] =
  {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

static char* put_two_digits(char* p, unsigned value) {
  *p++ = (char)('0' + (int)((value / 10) % 10));
  *p++ = (char)('0' + (int)(value % 10));
  return p;
}

size_t cttp_format_http_date(int64_t unix_seconds, char out[CTTP_HTTP_DATE_LEN]) {
  int64_t days = unix_seconds / 86400;
  int64_t secs = unix_seconds % 86400;
  if (secs < 0) {
    secs += 86400;
    days -= 1;
  }

  int64_t year;
  unsigned month;
  unsigned day;
  civil_from_days(days, &year, &month, &day);

  /* 1970-01-01 was a Thursday and Sunday is index 0. */
  unsigned weekday = (unsigned)(((days % 7) + 11) % 7);
  unsigned hour = (unsigned)(secs / 3600);
  unsigned minute = (unsigned)((secs % 3600) / 60);
  unsigned second = (unsigned)(secs % 60);

  if (year < 0) year = 0;
  if (year > 9999) year = 9999;
  unsigned y = (unsigned)year;

  char* p = out;
  *p++ = weekday_names[weekday][0];
  *p++ = weekday_names[weekday][1];
  *p++ = weekday_names[weekday][2];
  *p++ = ',';
  *p++ = ' ';
  p = put_two_digits(p, day);
  *p++ = ' ';
  *p++ = month_names[month - 1][0];
  *p++ = month_names[month - 1][1];
  *p++ = month_names[month - 1][2];
  *p++ = ' ';
  *p++ = (char)('0' + (int)((y / 1000) % 10));
  *p++ = (char)('0' + (int)((y / 100) % 10));
  *p++ = (char)('0' + (int)((y / 10) % 10));
  *p++ = (char)('0' + (int)(y % 10));
  *p++ = ' ';
  p = put_two_digits(p, hour);
  *p++ = ':';
  p = put_two_digits(p, minute);
  *p++ = ':';
  p = put_two_digits(p, second);
  *p++ = ' ';
  *p++ = 'G';
  *p++ = 'M';
  *p++ = 'T';
  return (size_t)(p - out);
}
