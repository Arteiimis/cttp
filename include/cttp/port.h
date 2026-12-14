/**
 * @file port.h
 * @brief The decorations a target needs on a public symbol.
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

#endif
