/* cttp - the C23 the MSVC C frontend does not have.

   Nothing here changes behaviour on clang, gcc or Apple clang. MSVC 14.5x with
   /std:c23 has [[nodiscard]], designated initializers, static_assert and typeof,
   but not constexpr, not a fixed enum underlying type, and not nullptr outside
   C++. The tree asks that question in one place instead of repeating the
   compiler test.

   CTTP_NULL rather than a redefinition of nullptr: a public header that defines
   a keyword macro breaks every translation unit that includes it, and hides the
   fix behind an error message about NULL.

   The enum macros take no arguments on purpose. `enum X MACRO(type) {` is not
   something clang-format parses as an enum: it rewrites the declaration as an
   initialiser and collapses the body onto one line. `enum X MACRO {` it leaves
   untouched. */
#ifndef CTTP_CTTP_PORT_H
#define CTTP_CTTP_PORT_H

#if defined(_MSC_VER) && !defined(__clang__)
  #define CTTP_MSVC_C23 1
  /* `0` is the one null pointer constant that converts to object *and* function
     pointers in C; `((void *)0)` does not cover the latter. */
  #define CTTP_NULL 0
  /* MSVC picks int for every enum, which an `enum : int` already is. The
     unsigned char and unsigned short enums become four bytes wide: sizeof
     (cttp_method) differs from the clang and gcc builds, while every struct
     that holds one of those fields keeps its size. */
  #define CTTP_ENUM_INT
  #define CTTP_ENUM_UINT
  #define CTTP_ENUM_UCHAR
  #define CTTP_ENUM_USHORT
  #define CTTP_ENUM_SIZE
#else
  #define CTTP_MSVC_C23 0
  #define CTTP_NULL nullptr
  #define CTTP_ENUM_INT : int
  #define CTTP_ENUM_UINT : unsigned
  #define CTTP_ENUM_UCHAR : unsigned char
  #define CTTP_ENUM_USHORT : unsigned short
  #define CTTP_ENUM_SIZE : size_t
#endif

#endif
