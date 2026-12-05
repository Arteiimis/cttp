#!/bin/sh
# Turns one Android ABI into the CTTP_OPENSSL prefix the build expects:
# <prefix>/include and <prefix>/lib/libssl.a + libcrypto.a.
#
# The default path downloads a pinned release of a static OpenSSL for Android and
# checks its sha256 before extracting anything. Static only, on purpose: a
# prebuilt .a is relinked into our own libcttp.so, so the 16 KB page requirement
# falls on our linker flags, while a prebuilt .so would have to be aligned itself
# and would ship a second copy of symbols the platform also carries.
#
# The prebuilt is a CI convenience, never the archive an application links: an
# application picks its own auditable OpenSSL source and points CTTP_OPENSSL at
# it. --from-source does the same job from a pinned tarball when a network or a
# third party is not acceptable.

set -eu

VERSION=3.5.3
BASE="https://github.com/217heidai/openssl_for_android/releases/download/$VERSION"

usage() {
  echo "usage: tools/openssl-android.sh <abi> [--from-source] [--out <dir>]" >&2
  echo "  abi: arm64-v8a | x86_64 | armeabi-v7a | x86" >&2
  exit 2
}

abi=${1:-}
if [ -z "$abi" ]; then usage; fi
shift

from_source=0
out=""
while [ $# -gt 0 ]; do
  case "$1" in
    --from-source) from_source=1 ;;
    --out)
      shift
      out=${1:-}
      ;;
    *) usage ;;
  esac
  if [ $# -gt 0 ]; then shift; fi
done

root=$(cd "$(dirname "$0")/.." && pwd)
out=${out:-$root/build/openssl-android/$abi}

pinned() {
  case "$1" in
    arm64-v8a) echo "089a37d9cd2f227be3caa34425bd1c3e6c8f4f1e07fe45cde4ca1c985762f05e" ;;
    x86_64) echo "63e61023c528f0c29db35c458e9c59ec9e281d2a95eb0e39fbf9853879cfea99" ;;
    *) echo "" ;;
  esac
}

target_of() {
  case "$1" in
    arm64-v8a) echo "android-arm64" ;;
    x86_64) echo "android-x86_64" ;;
    armeabi-v7a) echo "android-arm" ;;
    x86) echo "android-x86" ;;
    *) echo "" ;;
  esac
}

verify() {
  prefix=$1
  if [ ! -f "$prefix/include/openssl/opensslv.h" ]; then
    echo "openssl-android: $prefix has no include/openssl/opensslv.h" >&2
    exit 1
  fi
  if [ ! -f "$prefix/lib/libssl.a" ] || [ ! -f "$prefix/lib/libcrypto.a" ]; then
    echo "openssl-android: $prefix has no static libssl.a and libcrypto.a" >&2
    exit 1
  fi
  if ! "$(command -v nm || command -v llvm-nm)" "$prefix/lib/libssl.a" 2>/dev/null | grep -q "T SSL_CTX_new"; then
    echo "openssl-android: $prefix/lib/libssl.a does not define SSL_CTX_new" >&2
    exit 1
  fi
}

if [ "$from_source" -eq 1 ]; then
  : "${ANDROID_NDK_HOME:?--from-source needs ANDROID_NDK_HOME pointing at an NDK}"
  target=$(target_of "$abi")
  if [ -z "$target" ]; then
    echo "openssl-android: no Configure target for $abi" >&2
    exit 2
  fi
  work=$root/build/openssl-android/src/$abi
  rm -rf "$work"
  mkdir -p "$work"
  tarball=$root/build/openssl-android/openssl-$VERSION.tar.gz
  if [ ! -f "$tarball" ]; then
    curl -fsSL -o "$tarball" "https://github.com/openssl/openssl/releases/download/openssl-$VERSION/openssl-$VERSION.tar.gz"
  fi
  tar -xzf "$tarball" -C "$work" --strip-components=1
  host_tag=linux-x86_64
  toolchain=$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/$host_tag/bin
  (
    cd "$work"
    PATH="$toolchain:$PATH" ./Configure "$target" no-shared no-tests no-docs --prefix="$out"
    PATH="$toolchain:$PATH" make -j"$(nproc 2>/dev/null || echo 4)"
    PATH="$toolchain:$PATH" make install_sw
  ) >&2
  verify "$out"
  echo "$out"
  exit 0
fi

digest=$(pinned "$abi")
if [ -z "$digest" ]; then
  echo "openssl-android: no pinned prebuilt for $abi; pass --from-source" >&2
  exit 2
fi

cache=$root/build/openssl-android
mkdir -p "$cache"
tarball=$cache/OpenSSL_${VERSION}_${abi}.tar.gz
if [ ! -f "$tarball" ]; then
  curl -fsSL -o "$tarball" "$BASE/OpenSSL_${VERSION}_${abi}.tar.gz"
fi
echo "$digest  $tarball" | sha256sum -c - >/dev/null

if [ -d "$out" ]; then rm -rf "$out"; fi
mkdir -p "$out"
tar -xzf "$tarball" -C "$out" --strip-components=1
if ! grep -q "OPENSSL_VERSION_TEXT.*$VERSION" "$out/include/openssl/opensslv.h"; then
  echo "openssl-android: $out is not OpenSSL $VERSION" >&2
  exit 1
fi
verify "$out"
echo "$out"
