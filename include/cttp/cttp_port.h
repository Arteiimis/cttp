/**
 * @file cttp_port.h
 * @brief The parts of C23 the MSVC C frontend does not have, behind one answer.
 *
 * MSVC 14.5x with /std:c23 has [[nodiscard]], designated initializers,
 * static_assert and typeof, but not constexpr, not a fixed enum underlying type,
 * and not nullptr outside C++. Nothing here changes behaviour on clang, gcc or
 * Apple clang.
 */
#ifndef CTTP_CTTP_PORT_H
#define CTTP_CTTP_PORT_H

/**
 * @brief 1 when the compiler is MSVC's C frontend, 0 otherwise.
 */
/**
 * @brief 1 when the compiler is MSVC's C frontend, 0 otherwise.
 *
 * Also defines the compatibility macros the other headers use: @c CTTP_NULL, the
 * null pointer constant, and @c CTTP_ENUM_INT, @c CTTP_ENUM_UINT,
 * @c CTTP_ENUM_UCHAR, @c CTTP_ENUM_USHORT and @c CTTP_ENUM_SIZE, the fixed enum
 * underlying types, which are empty on a compiler that refuses them.
 */
#if defined(_MSC_VER) && !defined(__clang__)
  #define CTTP_MSVC_C23 1
  #define CTTP_NULL 0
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
