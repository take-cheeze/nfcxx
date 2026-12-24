#!/usr/bin/env bash
# Build the Lua that lib/poly embeds with the HOST compilers (gcc and g++), for machines where nfcxx itself is not built
# (tests/uop/run_poly.sh with UOP_HOST=1): the same version and settings as scripts/setup-poly-lua.sh (ldo.c as C++),
# without nfcc or nfcxx and without any patch. JavaScript (nfcast-js, lib/ast/js) is built from source with the program. Ruby (nfcast-rb) is scripts/setup-poly-rb.sh and Go (yaegi) scripts/setup-poly-go.sh,
# which already use the host's compilers, and Python is the system CPython; none of them is built here.
#   scripts/setup-poly-host.sh lua             builds build/poly-host/<language>/{lib,include}
#   FORCE=1                                    rebuild even if the library exists
# Exit status: 0 built (or up to date); 3 cannot be built here (a tool or a download is missing); 1 the build failed.
# Sources, at the pins of the other setup scripts: Lua 5.4.9 as the source tarball of the Ubuntu archive (checked against the
# sha256 below; the upstream tag tarball of GitHub is tried first). Needs curl, tar, gcc, g++, ar.
exec "$(dirname "$0")/setup-poly-host.rb" "$@"
