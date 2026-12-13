/**
 * @file port.h
 * @brief The parts of C23 the MSVC C frontend does not have, behind one answer.
 *
 * MSVC 14.5x with /std:c23 has [[nodiscard]], designated initializers,
 * static_assert and typeof, but not constexpr, not a fixed enum underlying type,
 * and not nullptr outside C++. Nothing here changes behaviour on clang, gcc or
 * Apple clang.
 */
#ifndef CTTP_PORT_H
#define CTTP_PORT_H

/**
 * @brief The decoration a Windows DLL needs on a declaration it exports.
 *
 * Empty on every other target: an ELF shared object and a Mach-O dylib export
 * every global they define, so the attribute would say nothing there. A Windows
 * build of a shared archive defines @c CTTP_EXPORT_CTTP while compiling the
 * core archive and @c CTTP_EXPORT_TLS while compiling the TLS one, because a
 * DLL exports only what was declared exported in the translation units that
 * built it - one macro for both would ask each DLL for the other's symbols.
 */
#if defined(_WIN32) && defined(CTTP_EXPORT_CTTP)
  #define CTTP_API __declspec(dllexport)
#else
  #define CTTP_API
#endif

#if defined(_WIN32) && defined(CTTP_EXPORT_TLS)
  #define CTTP_TLS_API __declspec(dllexport)
#else
  #define CTTP_TLS_API
#endif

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
