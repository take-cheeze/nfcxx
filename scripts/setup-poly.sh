#!/usr/bin/env bash
# Build the mruby that lib/poly (nfcpoly) embeds, with C++ exceptions, into build/poly/<backend>/:
#   lib/libmruby.a    the mruby VM, the compiler (scripts are parsed at run time) and the gems of scripts/mruby-rt-config.rb
#   include/          mruby.h, mruby/*.h and the generated headers; give the host program -I build/poly/<backend>/include
# C sources are compiled by nfcc and the files that mruby builds as C++ under MRB_USE_CXX_EXCEPTION (vm.c, error.c, gc.c
# and the compiler gem's parser and code generator) by nfcxx, so mruby's raise is a throw on EDG's exception runtime.
# See docs/notes/poly.md.
#   NFCXX_BACKEND=pathb|gcc   back end of both compilers (default pathb); one build tree per back end
#   FORCE=1                 rebuild even if the library is newer than the config and this script
# Needs ruby and the rake gem (the same bootstrap as scripts/setup-mruby.sh), EDG (scripts/setup-edg.sh) and, for the
# pathb back end, the Path B harness (scripts/setup-pathb.sh). The mruby source is fetched from GitHub at the pin below, unpatched.
exec "$(dirname "$0")/setup-poly.rb" "$@"
