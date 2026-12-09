#!/usr/bin/env bash
# Build the driver's compiled helpers (scripts/nfcxx-mrbbc.rb) into build/mrbbc-scripts when their prerequisites are here,
# else say in one line why not and succeed: the helpers are optional (the driver runs its Ruby without them), so a setup never
# fails for want of them. scripts/setup-qbe.sh runs this at its end (not under CI; NFCXX_SETUP_MRBBC_SCRIPTS=0|1 decides).
#
# Up-to-date helpers are not rebuilt (their stamps' digests match), so a rerun takes about a second. A build needs:
#   QBE (scripts/setup-qbe.sh), the bundler gems (bundle install: bc2cpp needs the Gemfile's prism), libuv's development files
#   (pkg-config libuv; libuv1-dev), a C and a C++ compiler, and the 3rd/mruby-onig-regexp submodule (its Onigmo tarball).
#   mrbbc_lower (scripts/setup-mrbbc.sh) and Onigmo (tests/mrbbc/runtime/onigmo.sh) are built here when missing.
#
#   scripts/setup-mrbbc-scripts.sh [--require]   --require (or NFCXX_SETUP_MRBBC_SCRIPTS_REQUIRE=1): a skip or a failed
#                                                build is an error (CI)
set -uo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
require=${NFCXX_SETUP_MRBBC_SCRIPTS_REQUIRE:-0}
[ "${1:-}" = --require ] && require=1
ruby=${RUBY:-ruby}

skip() {
  echo "setup-mrbbc-scripts: skipped, $1; the driver runs its Ruby helpers" >&2
  [ "$require" = 1 ] && exit 1
  exit 0
}

command -v "$ruby" >/dev/null 2>&1 || skip "no ruby"
# nothing to build: refreshes the times of helpers whose inputs are unchanged (needs no gems)
if "$ruby" "$root/scripts/setup-mrbbc-scripts.rb" --all --check >/dev/null 2>&1; then
  echo "setup-mrbbc-scripts: the compiled helpers are up to date ($root/build/mrbbc-scripts)"
  exit 0
fi
qbe=${QBE:-$root/build/qbe/qbe}
[ -x "$qbe" ] || skip "no QBE at $qbe (scripts/setup-qbe.sh)"
command -v "${CC:-cc}" >/dev/null 2>&1 || skip "no C compiler (${CC:-cc})"
command -v "${CXX:-c++}" >/dev/null 2>&1 || [ -x "$root/build/mrbbc/mrbbc_lower" ] || skip "no C++ compiler for mrbbc_lower (${CXX:-c++})"
command -v pkg-config >/dev/null 2>&1 && pkg-config --exists libuv || skip "no libuv development files (pkg-config libuv; e.g. apt install libuv1-dev pkg-config)"
[ -f "${MRBBC_ONIGMO_TAR:-$root/3rd/mruby-onig-regexp/onigmo-6.2.0.tar.gz}" ] || [ -f "${MRBBC_ONIGMO_DIR:-$root/build/mrbbc-onigmo}/onigmo-6.2.0/.libs/libonigmo.a" ] ||
  skip "no Onigmo (git submodule update --init 3rd/mruby-onig-regexp)"
command -v bundle >/dev/null 2>&1 || skip "no bundler (gem install bundler, then bundle install)"
(cd "$root" && bundle check >/dev/null 2>&1) || skip "the Gemfile's gems are not installed (bundle install)"

bash "$root/tests/mrbbc/runtime/onigmo.sh" >/dev/null || skip "the Onigmo build failed (see build/mrbbc-onigmo)"
echo "setup-mrbbc-scripts: building the compiled helpers (about a minute)"
if ! (cd "$root" && bundle exec "$ruby" scripts/setup-mrbbc-scripts.rb --all); then
  echo "setup-mrbbc-scripts: the build failed (above); the driver runs its Ruby helpers" >&2
  [ "$require" = 1 ] && exit 1
fi
exit 0
