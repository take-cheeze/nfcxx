#!/usr/bin/env bash
# Generate the Win32 API table of lib/poly/nfcpoly_win32_meta.h into build/poly-win32meta/:
#   nfcpoly_win32_meta.c   integer constants and enum members, exported functions with their DLL and parameter types (~6 MB of
#                          plain C data; compile it with -I lib/poly)
# The source is Microsoft's win32metadata: Windows.Win32.winmd (ECMA-335 metadata) of the NuGet package
# Microsoft.Windows.SDK.Win32Metadata, pinned below by version and sha256, downloaded from api.nuget.org into
# build/poly-win32meta/ and read by scripts/gen-poly-win32meta.rb (Ruby, stdlib only). tests/poly/win32meta-check.sh checks the
# table against MinGW-w64's headers. See docs/notes/poly.md, "System calls and the Win32 API".
# Needs ruby, curl (or wget), sha256sum (or shasum) and unzip (or python3) for the first run; later runs reuse the package.
#   FORCE=1   regenerate even if the table is newer than this script and the generator
#   POLY_WIN32META_DIR=DIR   work in DIR instead of build/poly-win32meta
# Exit status: 0 generated (or up to date); 3 cannot be generated here (no ruby, no download tool, api.nuget.org unreachable):
# the last line is "setup-poly-win32meta: <reason>"; 1 the generation failed.
set -u
cd "$(dirname "$0")/.."
version=71.0.45-preview
sha256=c26f8ac7190dcd5599d074b534c5e2c1860cca84e107a63090ac22aceb7ad556
url=https://api.nuget.org/v3-flatcontainer/microsoft.windows.sdk.win32metadata/$version/microsoft.windows.sdk.win32metadata.$version.nupkg
work=${POLY_WIN32META_DIR:-$PWD/build/poly-win32meta}
gen=scripts/gen-poly-win32meta.rb
out=$work/nfcpoly_win32_meta.c
pkg=$work/microsoft.windows.sdk.win32metadata.$version.nupkg
winmd=$work/$version/Windows.Win32.winmd
skip() { echo "setup-poly-win32meta: $*" >&2; exit 3; }
die() { echo "setup-poly-win32meta: $*" >&2; exit 1; }

if [ -z "${FORCE:-}" ] && [ -f "$out" ] && [ "$out" -nt "$0" ] && [ "$out" -nt "$gen" ] && grep -q "^const char nfcpoly_w32_version\[\] = \"$version\";" "$out"; then
  exit 0
fi
command -v ruby >/dev/null || skip "ruby not found (the generator is scripts/gen-poly-win32meta.rb)"
mkdir -p "$work" || die "cannot create $work"

sum() {
  if command -v sha256sum >/dev/null; then sha256sum "$1" | cut -d' ' -f1
  elif command -v shasum >/dev/null; then shasum -a 256 "$1" | cut -d' ' -f1
  else ruby -rdigest -e 'puts Digest::SHA256.file(ARGV[0]).hexdigest' "$1"; fi
}

if [ ! -f "$pkg" ] || [ "$(sum "$pkg")" != "$sha256" ]; then
  rm -f "$pkg" "$pkg.part"
  if command -v curl >/dev/null; then
    curl -sSfL --retry 2 -o "$pkg.part" "$url" || { rm -f "$pkg.part"; skip "cannot download $url (curl failed)"; }
  elif command -v wget >/dev/null; then
    wget -q -O "$pkg.part" "$url" || { rm -f "$pkg.part"; skip "cannot download $url (wget failed)"; }
  else
    skip "neither curl nor wget found to download $url"
  fi
  got=$(sum "$pkg.part")
  [ "$got" = "$sha256" ] || { rm -f "$pkg.part"; die "sha256 mismatch for $url: got $got, expected $sha256"; }
  mv "$pkg.part" "$pkg" || die "cannot write $pkg"
  rm -rf "$work/$version"
fi

if [ ! -f "$winmd" ]; then
  rm -rf "$work/$version.tmp"; mkdir -p "$work/$version.tmp" || die "cannot create $work/$version.tmp"
  if command -v unzip >/dev/null; then
    unzip -q -o "$pkg" Windows.Win32.winmd -d "$work/$version.tmp" || die "unzip failed on $pkg"
  elif command -v python3 >/dev/null; then
    python3 -I -c 'import sys, zipfile; zipfile.ZipFile(sys.argv[1]).extract("Windows.Win32.winmd", sys.argv[2])' "$pkg" "$work/$version.tmp" ||
      die "python3 zipfile failed on $pkg"
  else
    skip "neither unzip nor python3 found to extract $pkg"
  fi
  [ -f "$work/$version.tmp/Windows.Win32.winmd" ] || die "$pkg has no Windows.Win32.winmd"
  rm -rf "$work/$version"; mv "$work/$version.tmp" "$work/$version" || die "cannot write $work/$version"
fi

ruby "$gen" "$winmd" "$version" "$out" || { rm -f "$out"; die "$gen failed"; }
