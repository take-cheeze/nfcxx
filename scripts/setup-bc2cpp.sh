#!/usr/bin/env bash
# Build the baked bc2cpp command with nfcxx's C++ runtime. Its Ruby sources run as mruby bytecode;
# this is the runner, not the experimental bc2cpp-self AOT build.
# BC2CPP_RPG_DIR / BC2CPP_WORLD_ROOT: an existing world; otherwise fetch the test world's pin.
# BC2CPP_RUNNER_CXX: C++ compiler (default nfcxx); NFCXX_BACKEND: nfcxx backend (default gcc).
# BC2CPP_RUNNER_BUILD_DIR: override the build directory; BC2CPP_BUILD_JOBS: rake jobs (default 8).
exec "$(dirname "$0")/setup-bc2cpp.rb" "$@"
