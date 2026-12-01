#ifndef CTTP_CHARS_H
#define CTTP_CHARS_H

#include <stdbool.h>

/* Byte classes shared by the parser, the writer and the string helpers, so each
   rule is written once. Internal: not part of the installed headers. */

/* 1 for every byte RFC 9110 allows in a token. The table is a lookup so the
   parser's hot loop costs one load per byte instead of a compare chain. */
static unsigned char const CTTP_TCHAR[256] = {
  ['!'] = 1, ['#'] = 1, ['$'] = 1, ['%'] = 1, ['&'] = 1, ['\''] = 1, ['*'] = 1, ['+'] = 1,
  ['-'] = 1, ['.'] = 1, ['0'] = 1, ['1'] = 1, ['2'] = 1, ['3'] = 1,  ['4'] = 1, ['5'] = 1,
  ['6'] = 1, ['7'] = 1, ['8'] = 1, ['9'] = 1, ['A'] = 1, ['B'] = 1,  ['C'] = 1, ['D'] = 1,
  ['E'] = 1, ['F'] = 1, ['G'] = 1, ['H'] = 1, ['I'] = 1, ['J'] = 1,  ['K'] = 1, ['L'] = 1,
  ['M'] = 1, ['N'] = 1, ['O'] = 1, ['P'] = 1, ['Q'] = 1, ['R'] = 1,  ['S'] = 1, ['T'] = 1,
  ['U'] = 1, ['V'] = 1, ['W'] = 1, ['X'] = 1, ['Y'] = 1, ['Z'] = 1,  ['^'] = 1, ['_'] = 1,
  ['`'] = 1, ['a'] = 1, ['b'] = 1, ['c'] = 1, ['d'] = 1, ['e'] = 1,  ['f'] = 1, ['g'] = 1,
  ['h'] = 1, ['i'] = 1, ['j'] = 1, ['k'] = 1, ['l'] = 1, ['m'] = 1,  ['n'] = 1, ['o'] = 1,
  ['p'] = 1, ['q'] = 1, ['r'] = 1, ['s'] = 1, ['t'] = 1, ['u'] = 1,  ['v'] = 1, ['w'] = 1,
  ['x'] = 1, ['y'] = 1, ['z'] = 1, ['|'] = 1, ['~'] = 1,
};

inline static bool is_tchar(unsigned char c) {
  return CTTP_TCHAR[c] != 0;
}

/* field-content: HTAB, SP and every visible byte, but not DEL and not other CTL */
inline static bool is_field_content_char(unsigned char c) {
  return (c >= 0x20 || c == '\t') && c != 0x7F;
}

inline static bool is_target_char(unsigned char c) {
  return c > 0x20 && c != 0x7F;
}

#endif
