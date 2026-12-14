#!/usr/bin/env bash
# bc2cpp world: optcarrot compiled by this repository's mrbbc backend (bc2cpp/tools/optcarrot_probe/mrbbc_run.rb).
# The world is the rpg-maker-clone checkout tests/bc2cpp/fetch.sh pins (its 3rd/optcarrot).
# The check is the video checksum of the 180-frame run on examples/Lan_Master.nes: 59662.
#   OPTCARROT_FRAMES=N        frames to run (default 180; the checksum is checked only for 180)
#   BC2CPP_RPG_DIR=dir        an existing rpg-maker-clone checkout instead of the pinned one (tests/bc2cpp/fetch.sh)
#   OPTCARROT_MRBBC_EXE=path  run this executable instead of compiling the bundle
cd "$(dirname "$0")/../.."
root=$PWD
. tests/bc2cpp/fetch.sh
want=59662; frames=${OPTCARROT_FRAMES:-180}
command -v ruby >/dev/null || { echo "SKIP bc2cpp optcarrot: ruby not installed"; exit 0; }
ruby -e 'exit Gem::Version.new(RUBY_VERSION) >= Gem::Version.new("4.0")' ||
  { echo "SKIP bc2cpp optcarrot: needs Ruby 4.0, have $(ruby -e 'print RUBY_VERSION')"; exit 0; }
ruby -e 'require "prism"' 2>/dev/null || { echo "SKIP bc2cpp optcarrot: the prism gem is missing"; exit 0; }
command -v pkg-config >/dev/null && pkg-config --exists libuv ||
  { echo "FAIL mrbbc optcarrot: needs libuv's development files (pkg-config libuv)"; exit 1; }

bc2cpp_fetch; status=$?
[ "$status" = 2 ] && exit 0 # a fetch failure is a network fault, not a result (fetch.sh printed why)
[ "$status" = 0 ] || exit 1
echo "bc2cpp: this tree, world rpg-maker-clone $(git -C "$bc2cpp_root" rev-parse --short HEAD)"
tree=$root/bc2cpp
export BC2CPP_TREE_ROOT=$tree BC2CPP_WORLD_ROOT=$bc2cpp_root

mkdir -p "$root/build/bc2cpp"
bundle=$root/build/bc2cpp/optcarrot.native.rb
OPTCARROT_NATIVE=1 ruby "$tree/tools/optcarrot_probe/build_bundle.rb" "$bundle" ||
  { echo "FAIL mrbbc optcarrot: bundling failed"; exit 1; }
ruby "$tree/tools/optcarrot_probe/mrbbc_run.rb" "$bundle" "$bc2cpp_root/3rd/optcarrot/examples/Lan_Master.nes" "$frames" \
  "$want" 2>&1 | tee "$root/build/bc2cpp/optcarrot.mrbbc.log"
[ "${PIPESTATUS[0]}" = 0 ] || { echo "FAIL mrbbc optcarrot"; exit 1; }
