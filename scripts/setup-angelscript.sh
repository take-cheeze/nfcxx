#!/usr/bin/env bash
# Build AngelScript 2.38.0 (the script library, https://www.angelcode.com/angelscript/) into build/angelscript: libangelscript.a,
# the scriptstdstring add-on (the script's `string`, std::string on the host) as scriptstdstring.o, the scriptarray and
# scriptdictionary add-ons as scriptarray.o and scriptdictionary.o, and include/ with angelscript.h and the add-ons' headers. lib/asbind (nfcasbind, docs/notes/reflection.md) and tests/angelscript use it.
#
# The library is built by the host C++ compiler ($CXX, default g++), not by nfcxx: what nfcxx compiles is the program that
# registers its classes with the engine (through nfcasbind), which then calls the g++-built library and is called back by
# it through AngelScript's native x64 calling conventions.
#
# The source is the upstream SDK as Debian and Ubuntu package it ("+ds": the upstream zip without its prebuilt files), from
# the Ubuntu archive, which reaches more networks than angelcode.com. The SHA-256 below is the one in that package's
# angelscript_2.38.0+ds-2.dsc; a mismatch stops the build. AngelScript is under the zlib license (angelscript.h).
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
version=2.38.0
url=http://archive.ubuntu.com/ubuntu/pool/universe/a/angelscript/angelscript_${version}+ds.orig.tar.xz
sha256=8db7b8c0b3f7af978b4097abcecf2153a878c4885d48c8058139731a5d6acdca
dest=$root/build/angelscript
src=$dest/src
cxx=${CXX:-g++}

sha256_of() { if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1" | cut -d' ' -f1; else shasum -a 256 "$1" | cut -d' ' -f1; fi; }

if [ ! -f "$src/.sha256" ] || [ "$(cat "$src/.sha256")" != "$sha256" ]; then
  tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
  curl -fsSL "$url" -o "$tmp/angelscript.tar.xz"
  got=$(sha256_of "$tmp/angelscript.tar.xz")
  [ "$got" = "$sha256" ] || { echo "setup-angelscript: $url has sha256 $got, expected $sha256" >&2; exit 1; }
  rm -rf "$src"; mkdir -p "$src"
  tar -xJf "$tmp/angelscript.tar.xz" -C "$src"
  echo "$sha256" > "$src/.sha256"
fi
sdk=$src/sdk
[ -f "$sdk/angelscript/include/angelscript.h" ] || { echo "setup-angelscript: no sdk/angelscript/include/angelscript.h in $src" >&2; exit 1; }

obj=$dest/obj
rm -rf "$obj" "$obj-portable" "$dest/include" "$dest/libangelscript.a" "$dest/libangelscript-portable.a" "$dest/scriptstdstring.o" \
  "$dest/scriptarray.o" "$dest/scriptdictionary.o" "$dest/weakref.o"; mkdir -p "$obj" "$obj-portable" "$dest/include"
jobs=$(nproc 2>/dev/null || echo 4)
# -fPIC: also linkable into a shared object (nfcxx -shared)
printf '%s\n' "$sdk"/angelscript/source/*.cpp | xargs -P "$jobs" -I{} sh -c \
  'f=$1; "$2" -O2 -fPIC -c "$f" -o "$3/$(basename "$f" .cpp).o"' _ {} "$cxx" "$obj"
ar rcs "$dest/libangelscript.a" "$obj"/*.o
# the same library built with AS_MAX_PORTABILITY: no native calls at all, only the generic calling convention (as on a
# target AngelScript has no native calls for); tests/angelscript/run.sh links the NFCASBIND_GENERIC builds with it, so a
# registration that is not generic fails. The add-ons choose their generic registrations at run time
# (asGetLibraryOptions), so one build of them serves both.
printf '%s\n' "$sdk"/angelscript/source/*.cpp | xargs -P "$jobs" -I{} sh -c \
  'f=$1; "$2" -O2 -fPIC -DAS_MAX_PORTABILITY -c "$f" -o "$3/$(basename "$f" .cpp).o"' _ {} "$cxx" "$obj-portable"
ar rcs "$dest/libangelscript-portable.a" "$obj-portable"/*.o
"$cxx" -O2 -fPIC -I"$sdk/angelscript/include" -c "$sdk/add_on/scriptstdstring/scriptstdstring.cpp" -o "$dest/scriptstdstring.o"
# the array add-on: nfcasbind maps std::vector<T> to array<T> when <scriptarray.h> is on the include path
"$cxx" -O2 -fPIC -I"$sdk/angelscript/include" -c "$sdk/add_on/scriptarray/scriptarray.cpp" -o "$dest/scriptarray.o"
# the dictionary add-on (it uses the array add-on): nfcasbind maps std::map / std::unordered_map<std::string, V> to dictionary
# when <scriptdictionary.h> is on the include path
"$cxx" -O2 -fPIC -I"$sdk/angelscript/include" -c "$sdk/add_on/scriptdictionary/scriptdictionary.cpp" -o "$dest/scriptdictionary.o"
# the weak reference add-on (weakref<T>, const_weakref<T>): tests/angelscript/kinds.cpp
"$cxx" -O2 -fPIC -I"$sdk/angelscript/include" -c "$sdk/add_on/weakref/weakref.cpp" -o "$dest/weakref.o"
cp "$sdk/angelscript/include/angelscript.h" "$sdk/add_on/scriptstdstring/scriptstdstring.h" \
  "$sdk/add_on/scriptarray/scriptarray.h" "$sdk/add_on/scriptdictionary/scriptdictionary.h" "$sdk/add_on/weakref/weakref.h" \
  "$dest/include/"
cat > "$dest/MANIFEST" <<MANIFEST
name: angelscript
version: $version
compiler: $("$cxx" --version | head -1)
source: $url
source-sha256: $sha256
license: zlib (sdk/angelscript/include/angelscript.h)
files: libangelscript.a libangelscript-portable.a scriptstdstring.o scriptarray.o scriptdictionary.o weakref.o include/angelscript.h include/scriptstdstring.h include/scriptarray.h include/scriptdictionary.h include/weakref.h MANIFEST
MANIFEST
echo "built $dest/libangelscript.a (AngelScript $(sed -n 's/^#define ANGELSCRIPT_VERSION_STRING *"\(.*\)"/\1/p' "$dest/include/angelscript.h"))"
