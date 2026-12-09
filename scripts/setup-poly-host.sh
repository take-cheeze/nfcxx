#!/usr/bin/env bash
# Build the interpreters that lib/poly embeds with the HOST compilers (gcc and g++), for machines where nfcxx itself is not built
# (tests/uop/run_poly.sh with UOP_HOST=1): the same engines and settings as scripts/setup-poly.sh (mruby with C++ exceptions),
# scripts/setup-poly-lua.sh (Lua with ldo.c as C++) and scripts/setup-poly-js.sh (QuickJS-NG, plain C), without nfcc or nfcxx and
# without any patch (the sources are built as they are, as setup-poly*.sh now do). Go (yaegi) is scripts/setup-poly-go.sh, which already uses the host's Go and gcc, and
# Python is the system CPython; neither is built here.
#   scripts/setup-poly-host.sh ruby|lua|js     builds build/poly-host/<language>/{lib,include}
#   FORCE=1                                    rebuild even if the library exists
# Exit status: 0 built (or up to date); 3 cannot be built here (a tool or a download is missing); 1 the build failed.
# Sources, at the pins of the other setup scripts: mruby 4.0.0 and Lua 5.4.9 as the source tarballs of the Ubuntu archive (checked
# against the sha256 below; the upstream tag tarball of GitHub is tried first) and QuickJS-NG v0.17.0 file by file from
# raw.githubusercontent.com at the commit of the tag. Needs curl, tar, gcc, g++, ar; ruby with rake for mruby.
exec "$(dirname "$0")/setup-poly-host.rb" "$@"
