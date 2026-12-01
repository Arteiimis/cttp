#ifndef CTTP_CHARS_H
#define CTTP_CHARS_H

#include <stdbool.h>

/* Byte classes shared by the parser, the writer and the string helpers, so each
   rule is written once. Internal: not part of the installed headers. */

inline static bool is_tchar(unsigned char c) {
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

/* field-content: HTAB, SP and every visible byte, but not DEL and not other CTL */
inline static bool is_field_content_char(unsigned char c) {
  return (c >= 0x20 || c == '\t') && c != 0x7F;
}

inline static bool is_target_char(unsigned char c) {
  return c > 0x20 && c != 0x7F;
}

#endif
