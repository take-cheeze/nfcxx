#!/usr/bin/env bash
# Install the Emscripten SDK (emsdk) into build/emsdk, at a pinned release, for the browser build of the Path B front end
# (PATHB_EMSCRIPTEN=1 scripts/setup-pathb.sh; docs/notes/pathb-wasm-frontend.md). Then, in the shell that builds:
#   source build/emsdk/emsdk_env.sh
# Does nothing if the pinned release is installed already.
exec "$(dirname "$0")/setup-emsdk.rb" "$@"
