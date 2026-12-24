#!/usr/bin/env bash
# Prepare a pinned, patched Discourse export and observe its Rails boot with the selected CRuby.
# Usage: scripts/discourse-discover.sh [--prepare-only|--prepared] [OUTPUT_DIR]; RUBY selects the interpreter,
# WORLD_PROBE a script to run (and record) after the boot; default worlds/discourse/probe.rb, empty for none.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
prepare_only=0
prepared=0
if [ "${1:-}" = --prepare-only ]; then prepare_only=1; shift;
elif [ "${1:-}" = --prepared ]; then prepared=1; shift; fi
if [ $# -gt 1 ]; then echo "usage: $0 [--prepare-only|--prepared] [OUTPUT_DIR]" >&2; exit 2; fi
output=${1:-$root/build/discourse-discovery}
mkdir -p "$output"
output=$(cd "$output" && pwd)
upstream=$output/upstream
pin=$(tr -d '[:space:]' < "$root/worlds/discourse/PIN")
stamp=$(cat "$root/worlds/discourse/PIN" "$root"/worlds/discourse/overlay/*.patch | sha256sum | cut -d ' ' -f 1)
if [ "$prepared" = 1 ]; then
  if [ ! -f "$output/source/.nfcxx-world-stamp" ] || [ "$(cat "$output/source/.nfcxx-world-stamp")" != "$stamp" ]; then
    echo "discourse-discover: no prepared source for the current pin and overlays; run --prepare-only first" >&2
    exit 1
  fi
else
  if [ ! -d "$upstream/.git" ]; then git init -q "$upstream"; fi
  if ! git -C "$upstream" cat-file -e "$pin^{commit}" 2>/dev/null; then
    git -C "$upstream" fetch --depth=1 https://github.com/discourse/discourse.git "$pin"
  fi
  "$root/scripts/world-overlay.sh" "$upstream" "$root/worlds/discourse" "$output/source"
  printf '%s\n' "$stamp" > "$output/source/.nfcxx-world-stamp"
fi
if [ "$prepare_only" = 1 ]; then
  echo "prepared $output/source"
  exit 0
fi
# The caller may pin Bundler groups and application settings. Always use this world's Gemfile, never the compiler's.
export BUNDLE_GEMFILE=$output/source/Gemfile
export BUNDLE_PATH=${BUNDLE_PATH:-$output/gems}
export BUNDLE_FROZEN=${BUNDLE_FROZEN:-true}
export BUNDLE_WITHOUT=${BUNDLE_WITHOUT:-development:test}
export RAILS_ENV=${RAILS_ENV:-production}
export DISABLE_BOOTSNAP=1
probe=${WORLD_PROBE-$root/worlds/discourse/probe.rb}
cd "$output/source"
exec "${RUBY:-ruby}" "$root/scripts/world-discover.rb" --root "$output/source" \
  --entry config/environment.rb --output "$output/manifest.json" --pin "$pin" \
  --overlay "$root/worlds/discourse/overlay" ${probe:+--probe "$probe"}
