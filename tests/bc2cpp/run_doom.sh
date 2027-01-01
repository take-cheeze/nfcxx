#!/usr/bin/env bash
# DOOM Ruby's headless render benchmark (github.com/khasinski/doom, `bin/doom --bench`) compiled by this repository's
# mrbbc backend (bc2cpp/tools/doom_probe/mrbbc_run.rb), on Freedoom's E1M1. The check is that the native program and CRuby,
# running the same bundle, draw the same pictures (the checksum line).
# Nothing of the engine (GPL-2.0) or of Freedoom (BSD) is in this repository: both are fetched into build/bc2cpp/doom, the
# engine at the commit below (the one monoruby's samples/web pins) and the levels from Freedoom's release. A fetch that
# fails is a network fault, not a result: the script says so and exits 0.
#   DOOM_FRAMES=N       frames to draw (default 60)
#   DOOM_WARMUP=N       frames drawn before the measured ones (default 0)
#   DOOM_DIR=dir        an existing DOOM Ruby checkout instead of the pinned one
#   DOOM_WAD=file       an existing freedoom1.wad (or doom1.wad) instead of the download
#   DOOM_MRBBC_EXE=path run this executable instead of compiling the bundle
# Not part of CI: it downloads 24 MB and builds for about a minute.
cd "$(dirname "$0")/../.."
root=$PWD
doom_pin=89c9252980663a00b6f12484ccb4cb559ac79e17
doom_url=https://github.com/khasinski/doom.git
freedoom=0.13.0
freedoom_url=https://github.com/freedoom/freedoom/releases/download/v$freedoom/freedoom-$freedoom.zip
command -v ruby >/dev/null || { echo "SKIP mrbbc doom: ruby not installed"; exit 0; }
ruby -e 'exit Gem::Version.new(RUBY_VERSION) >= Gem::Version.new("4.0")' ||
  { echo "SKIP mrbbc doom: needs Ruby 4.0, have $(ruby -e 'print RUBY_VERSION')"; exit 0; }
ruby -e 'require "prism"' 2>/dev/null || { echo "SKIP mrbbc doom: the prism gem is missing"; exit 0; }
command -v pkg-config >/dev/null && pkg-config --exists libuv ||
  { echo "FAIL mrbbc doom: needs libuv's development files (pkg-config libuv)"; exit 1; }

dir=$root/build/bc2cpp/doom
mkdir -p "$dir"
src=${DOOM_DIR:-$dir/src}
if [ -z "${DOOM_DIR:-}" ] && [ "$(git -C "$src" rev-parse -q --verify HEAD 2>/dev/null)" != "$doom_pin" ]; then
  rm -rf "$src" && git init -q "$src" &&
    git -C "$src" fetch -q --depth 1 "$doom_url" "$doom_pin" && git -C "$src" checkout -q FETCH_HEAD ||
    { echo "SKIP mrbbc doom: fetching $doom_url $doom_pin failed"; exit 0; }
fi
wad=${DOOM_WAD:-$dir/freedoom1.wad}
if [ ! -s "$wad" ]; then
  command -v curl >/dev/null && command -v unzip >/dev/null || { echo "SKIP mrbbc doom: needs curl and unzip for Freedoom"; exit 0; }
  curl -fsSL -o "$dir/freedoom.zip" "$freedoom_url" && unzip -p "$dir/freedoom.zip" "freedoom-$freedoom/freedoom1.wad" > "$wad.part" &&
    mv "$wad.part" "$wad" || { rm -f "$wad.part"; echo "SKIP mrbbc doom: fetching Freedoom $freedoom failed"; exit 0; }
  rm -f "$dir/freedoom.zip"
fi

bundle=$dir/doom.native.rb
ruby bc2cpp/tools/doom_probe/build_bundle.rb "$src" "$bundle" || { echo "FAIL mrbbc doom: bundling failed"; exit 1; }
ruby bc2cpp/tools/doom_probe/mrbbc_run.rb "$bundle" "$wad" "${DOOM_FRAMES:-60}" "${DOOM_WARMUP:-0}" 2>&1 | tee "$dir/doom.mrbbc.log"
[ "${PIPESTATUS[0]}" = 0 ] || { echo "FAIL mrbbc doom"; exit 1; }
