#!/usr/bin/env bash
# --eval-store, "copy --profile", "store make-content-addressed" between stores, "store roots-daemon" and the events of copies
# (docs/notes/nix.md): stores.sh NFCNIX prints what they give. Run it in a new directory, with the sandbox-paths of run.sh in NIX_CONFIG.
N=$1 d=$PWD
export HOME=$d/h NFCXX_NIX_STORE=$d/st NIX_CONF_DIR=$d/no-conf no_proxy=127.0.0.1 TERM=dumb LC_ALL=C; mkdir h
unset XDG_CONFIG_HOME XDG_CACHE_HOME NIX_PATH
clean() { sed -E "s,$d,D,g; s,[a-z0-9]{32}-,HASH-,g; s,\"id\":[0-9]+,\"id\":N,g; s,\"/proc/[0-9]+\",\"/proc/N\","; }
t() { echo "--- $*" | clean; "$N" "$@" </dev/null 2>&1 | clean; [ "${PIPESTATUS[0]}" = 0 ] || echo "exit"; }
cat > d.nix <<'F'
let a = derivation { name = "ea"; system = builtins.currentSystem; builder = "/bin/sh"; args = [ "-c" "echo a > $out" ]; };
in derivation { name = "eb"; system = builtins.currentSystem; builder = "/bin/sh"; args = [ "-c" "echo ${a} $out > $out" ]; }
F

echo "=== --eval-store"
t build -f d.nix --eval-store es --print-out-paths --cores 3 | grep -v "^building\|^  /nix"; readlink result | clean; ls st/nix/store es/nix/store | clean | sort
t build -f d.nix --eval-store es --json --no-link; t eval -f d.nix outPath --eval-store es2; t path-info -r -f d.nix --eval-store es
t build -f d.nix --eval-store auto --no-link; t run -f d.nix --eval-store es; t eval --expr 1 --eval-store ssh://x; t build -f d.nix --eval-store es --dry-run

echo "=== copy --profile"
P=$("$N" eval --raw -f d.nix outPath)
t copy --to "file://$d/c" $P; t copy --from "file://$d/c" --no-check-sigs --profile "$d/prof" $P --store s2; readlink prof prof-1-link | clean; t copy --to s3 --profile "$d/p2" $P

echo "=== make-content-addressed"
c() { "$N" store make-content-addressed --json $P "$@" 2>/dev/null; }
r=$(c); [ -n "$r" ] && [ "$r" = "$(c --to "file://$d/c2")" ] && [ "$r" = "$(c --from "file://$d/c" --to s4 --store s5)" ] && [ "$r" = "$(c --from s2 --store s6)" ] && echo "the same from and to everywhere"
ls c2/*.narinfo | wc -l; for s in s4 s5 s6; do ls $s/nix/store | clean; t store verify --all --store $s; done; t store make-content-addressed --from s6 $P

echo "=== roots-daemon"
t nix-store --gc --print-roots --store "local?root=$d/st&use-roots-daemon=true"
"$N" store roots-daemon 2> roots.err & R=$!; X=$P sleep 60 & H=$!
for i in $(seq 100); do [ -S st/nix/var/nix/gc-roots-socket/socket ] && grep -q listening roots.err && break; sleep 0.1; done
t nix-store --gc --print-roots --store "local?root=$d/st&use-roots-daemon=true" | sort
kill $H $R; wait $R; echo "end $?"; clean < roots.err; ls st/nix/var/nix/gc-roots-socket

echo "=== events"
t copy --to s9 $P --log-format internal-json
t copy --from "file://$d/c" $P --store s7 --no-check-sigs --log-format internal-json | grep '"type":100\|\[120,120,\|\[208,208,' | sort -u
t eval --impure --expr 'builtins.fetchurl "http://127.0.0.1:1/x"' --download-attempts 1 --log-format internal-json | grep -v '"msg"'
