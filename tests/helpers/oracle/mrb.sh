#!/usr/bin/env bash
# Run one of the build's Ruby scripts: scripts/mrb script.rb [args...]
# Under CRuby (ruby on PATH); MRB names an mruby interpreter to run it on instead (a test reference), which must be
# executable. (scripts/mrb.rb also runs a fresh native mrbbc build of the script first; the scratch trees have none.)
if [ -n "${MRB:-}" ]; then
  [ -x "$MRB" ] || { echo "mrb: $MRB is not executable" >&2; exit 1; }
  exec "$MRB" "$@"
fi
exec ruby "$@"
