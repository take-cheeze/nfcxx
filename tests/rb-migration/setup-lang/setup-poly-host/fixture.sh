mkdir -p build/poly-host
cat > "$SB/stubs/curl" <<'S'
out=""; prev=""; url=""
for a in "$@"; do [ "$prev" = -o ] && out=$a; prev=$a; url=$a; done
[ -n "$out" ] && : > "$out"
exit 0
S
cat > "$SB/stubs/tar" <<'S'
dir=""; prev=""
for a in "$@"; do [ "$prev" = -C ] && dir=$a; prev=$a; done
mkdir -p "$dir/src" "$dir/include"
for f in lapi ldo lua luac lstate; do : > "$dir/src/$f.c"; done
for h in lua luaconf lauxlib lualib; do : > "$dir/src/$h.h"; done
S
