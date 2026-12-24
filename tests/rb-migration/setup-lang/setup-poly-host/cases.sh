# The fixture: curl (creates its -o file), tar (makes the source tree of a tarball). The default outcome of each step is a
# success.
c usage-none "" "" ''
c usage-bad "" "gcc" ''
c usage-js "" "js" ''
c usage-ruby "" "ruby" ''
c lua-ok "" "lua" ''
c built-exists "" "lua" 'mkdir -p build/poly-host/lua && : > build/poly-host/lua/.built'
c force-built "FORCE=1" "lua" 'mkdir -p build/poly-host/lua && : > build/poly-host/lua/.built'
c no-curl "" "lua" 'rm -f "$SB/bin/curl"'
c no-tar "" "lua" 'rm -f "$SB/bin/tar"'
c no-gcc "" "lua" 'rm -f "$SB/bin/gcc"'
c no-gpp "" "lua" 'rm -f "$SB/bin/g++"'
c no-ar "" "lua" 'rm -f "$SB/bin/ar"'
c lua-github-fails "" "lua" 'cat > "$SB/stubs/curl" <<"S"
out=""; prev=""; url=""
for a in "$@"; do [ "$prev" = -o ] && out=$a; prev=$a; url=$a; done
case "$url" in *github*) exit 22;; esac
[ -n "$out" ] && echo x > "$out"
exit 0
S'
c curl-all-fail "" "lua" 'cat > "$SB/stubs/curl" <<"S"
exit 22
S'
c lua-gcc-fails "" "lua" 'cat > "$SB/stubs/gcc" <<"S"
echo "gcc: error"; exit 1
S'
c lua-gpp-fails "" "lua" 'cat > "$SB/stubs/g++" <<"S"
echo "g++: error"; exit 1
S'
c lua-ar-fails "" "lua" 'cat > "$SB/stubs/ar" <<"S"
exit 1
S'
c lua-no-include "" "lua" 'cat > "$SB/stubs/tar" <<"S"
dir=""; prev=""
for a in "$@"; do [ "$prev" = -C ] && dir=$a; prev=$a; done
mkdir -p "$dir/src"; : > "$dir/src/lua.c"; : > "$dir/src/lapi.c"
S'
