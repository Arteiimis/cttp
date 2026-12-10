#include "cttp/core.h"

#include <string.h>

#include "chars.h"

unsigned char cttp_lower(unsigned char c) {
  return (c >= 'A' && c <= 'Z') ? (unsigned char)(c + ('a' - 'A')) : c;
}

cttp_str cttp_s(char const* cstr) {
  if (!cstr) return CTTP_NIL;
  size_t n = 0;
  while (cstr[n] != '\0') n++;
  return (cttp_str){.data = cstr, .len = n};
}

bool cttp_eq(cttp_str a, cttp_str b) {
  if (a.len != b.len) return false;
  return a.len == 0 || memcmp(a.data, b.data, a.len) == 0;
}

static unsigned long long fold_ascii_8(unsigned long long w) {
  unsigned long long const ASCII_HIGHS = 0x8080808080808080ULL;
  unsigned long long const ASCII_LOWS = 0x7F7F7F7F7F7F7F7FULL;
  unsigned long long const low = w & ASCII_LOWS;
  unsigned long long const at_least_a = (low + 0x3F3F3F3F3F3F3F3FULL) & ASCII_HIGHS;
  unsigned long long const at_least_brace = (low + 0x2626262626262626ULL) & ASCII_HIGHS;
  unsigned long long const upper = at_least_a & ~at_least_brace & ~(w & ASCII_HIGHS);
  return w | (upper >> 2);
}

static bool eq_ci_bytes(char const* a, char const* b, size_t n) {
  size_t i = 0;
#if CT_HAS_SSE2
  __m128i const A_MINUS_ONE = _mm_set1_epi8((char)0x40);
  __m128i const Z_PLUS_ONE = _mm_set1_epi8((char)0x5B);
  __m128i const LOWERCASE_BIT = _mm_set1_epi8((char)0x20);
  for (; i + 16 <= n; i += 16) {
    __m128i va;
    __m128i vb;
    memcpy(&va, a + i, sizeof va);
    memcpy(&vb, b + i, sizeof vb);
    va = _mm_or_si128(
      va,
      _mm_and_si128(
        _mm_and_si128(_mm_cmpgt_epi8(va, A_MINUS_ONE), _mm_cmplt_epi8(va, Z_PLUS_ONE)),
        LOWERCASE_BIT
      )
    );
    vb = _mm_or_si128(
      vb,
      _mm_and_si128(
        _mm_and_si128(_mm_cmpgt_epi8(vb, A_MINUS_ONE), _mm_cmplt_epi8(vb, Z_PLUS_ONE)),
        LOWERCASE_BIT
      )
    );
    if (_mm_movemask_epi8(_mm_cmpeq_epi8(va, vb)) != 0xFFFF) return false;
  }
#endif
  for (; i + 8 <= n; i += 8) {
    unsigned long long wa;
    unsigned long long wb;
    memcpy(&wa, a + i, sizeof wa);
    memcpy(&wb, b + i, sizeof wb);
    if (fold_ascii_8(wa) != fold_ascii_8(wb)) return false;
  }
  for (; i < n; i++) {
    if (cttp_lower((unsigned char)a[i]) != cttp_lower((unsigned char)b[i])) return false;
  }
  return true;
}

bool cttp_eq_ci(cttp_str a, cttp_str b) {
  if (a.len != b.len) return false;
  return a.len == 0 || eq_ci_bytes(a.data, b.data, a.len);
}

cttp_str cttp_trim(cttp_str s) {
  size_t begin = 0;
  size_t end = s.len;
  while (begin < end && (s.data[begin] == ' ' || s.data[begin] == '\t')) begin++;
  while (end > begin && (s.data[end - 1] == ' ' || s.data[end - 1] == '\t')) end--;
  return (cttp_str){.data = s.data + begin, .len = end - begin};
}

bool cttp_is_token(cttp_str s) {
  if (s.len == 0) return false;
  for (size_t i = 0; i < s.len; i++) {
    if (!is_tchar((unsigned char)s.data[i])) return false;
  }
  return true;
}

bool cttp_is_field(cttp_str s) {
  for (size_t i = 0; i < s.len; i++) {
    if (!is_field_content_char((unsigned char)s.data[i])) return false;
  }
  return true;
}

bool cttp_is_target(cttp_str s) {
  for (size_t i = 0; i < s.len; i++) {
    if (!is_target_char((unsigned char)s.data[i])) return false;
  }
  return true;
}

cttp_result cttp_u64(cttp_str s, uint64_t* out) {
  if (s.len == 0 || !out) return CTTP_EINVAL;
  uint64_t value = 0;
  for (size_t i = 0; i < s.len; i++) {
    unsigned char c = (unsigned char)s.data[i];
    if (c < '0' || c > '9') return CTTP_EINVAL;
    unsigned digit = (unsigned)(c - '0');
    if (value > (UINT64_MAX - digit) / 10) return CTTP_EOVERFLOW;
    value = (value * 10) + digit;
  }
  *out = value;
  return CTTP_OK;
}

bool cttp_list_next(cttp_str list, size_t* cursor, cttp_str* item) {
  if (!cursor || !item || *cursor > list.len) return false;
  size_t begin = *cursor;
  size_t end = begin;
  while (end < list.len && list.data[end] != ',') end++;
  *item = cttp_trim((cttp_str){.data = list.data + begin, .len = end - begin});
  *cursor = end + 1;
  return true;
}

bool cttp_list_has(cttp_str list, cttp_str token) {
  size_t cursor = 0;
  cttp_str item;
  while (cttp_list_next(list, &cursor, &item)) {
    if (cttp_eq_ci(item, token)) return true;
  }
  return false;
}

cttp_str cttp_result_name(cttp_result r) {
  switch (r) {
    case CTTP_OK          : return CTTP_LIT("CTTP_OK");
    case CTTP_NEED_MORE   : return CTTP_LIT("CTTP_NEED_MORE");
    case CTTP_EDONE       : return CTTP_LIT("CTTP_EDONE");
    case CTTP_EPROTO      : return CTTP_LIT("CTTP_EPROTO");
    case CTTP_EUNSUPPORTED: return CTTP_LIT("CTTP_EUNSUPPORTED");
    case CTTP_ELIMIT      : return CTTP_LIT("CTTP_ELIMIT");
    case CTTP_EOVERFLOW   : return CTTP_LIT("CTTP_EOVERFLOW");
    case CTTP_ENOSPC      : return CTTP_LIT("CTTP_ENOSPC");
    case CTTP_EINVAL      : return CTTP_LIT("CTTP_EINVAL");
    case CTTP_ECLOSED     : return CTTP_LIT("CTTP_ECLOSED");
    case CTTP_ETIMEDOUT   : return CTTP_LIT("CTTP_ETIMEDOUT");
  }
  return CTTP_LIT("CTTP_EUNKNOWN");
}

static const struct {
  cttp_str name;
  cttp_method method;
} method_table[] = {
  {CTTP_LIT_INIT("GET"), CTTP_M_GET},
  {CTTP_LIT_INIT("HEAD"), CTTP_M_HEAD},
  {CTTP_LIT_INIT("POST"), CTTP_M_POST},
  {CTTP_LIT_INIT("PUT"), CTTP_M_PUT},
  {CTTP_LIT_INIT("DELETE"), CTTP_M_DELETE},
  {CTTP_LIT_INIT("CONNECT"), CTTP_M_CONNECT},
  {CTTP_LIT_INIT("OPTIONS"), CTTP_M_OPTIONS},
  {CTTP_LIT_INIT("TRACE"), CTTP_M_TRACE},
  {CTTP_LIT_INIT("PATCH"), CTTP_M_PATCH}
};

cttp_str cttp_method_name(cttp_method m) {
  for (size_t i = 0; i < sizeof(method_table) / sizeof(method_table[0]); i++) {
    if (method_table[i].method == m) return method_table[i].name;
  }
  return CTTP_NIL;
}

cttp_method cttp_method_of(cttp_str token) {
  for (size_t i = 0; i < sizeof(method_table) / sizeof(method_table[0]); i++) {
    if (cttp_eq(token, method_table[i].name)) return method_table[i].method;
  }
  return CTTP_M_OTHER;
}

bool cttp_method_is_idempotent(cttp_method m) {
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

bool cttp_method_allows_body(cttp_method m) {
  switch (m) {
    case CTTP_M_POST :
    case CTTP_M_PUT  :
    case CTTP_M_PATCH: return true;
    default          : return false;
  }
}

static void civil_from_days(int64_t days, int64_t* year, unsigned* month, unsigned* day) {
  int64_t z = days + 719468;
  int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  unsigned doe = (unsigned)(z - (era * 146097));
  unsigned yoe = (doe - (doe / 1460) + (doe / 36524) - (doe / 146096)) / 365;
  int64_t y = (int64_t)yoe + (era * 400);
  unsigned doy = doe - ((365 * yoe) + (yoe / 4) - (yoe / 100));
  unsigned mp = ((5 * doy) + 2) / 153;
  unsigned d = doy - (((153 * mp) + 2) / 5) + 1;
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

size_t cttp_date_format(int64_t unix_seconds, char out[CTTP_HTTP_DATE_LEN]) {
  if (!out) return 0;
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
