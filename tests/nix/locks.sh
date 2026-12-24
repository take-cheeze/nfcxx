#!/usr/bin/env bash
# locks.sh TOOL...: how a flake's lock file changes with its inputs, overrides and updates, for tests/nix/run.sh.
# locks.expected is what stock Nix 2.34.6 does (locks.sh nix --store DIR). Run in a new, empty directory; HOME is made in it.
set -u
T=$PWD
export HOME=$T/h NFCXX_NIX_STORE=${NFCXX_NIX_STORE:-$T/store}; unset XDG_CONFIG_HOME XDG_CACHE_HOME; mkdir h
export GIT_AUTHOR_NAME=t GIT_AUTHOR_EMAIL=t@example.org GIT_COMMITTER_NAME=t GIT_COMMITTER_EMAIL=t@example.org
export NIX_CONFIG="experimental-features = nix-command flakes
substituters =
warn-dirty = false
flake-registry = $T/reg.json"
git config --global init.defaultBranch main
new() { mkdir -p $1; (cd $1; git init -q; cat > flake.nix; git add .; git commit -qm $1-1); }
echo "{\"version\":2,\"flakes\":[$(for x in a b c; do echo "{\"from\":{\"type\":\"indirect\",\"id\":\"$x\"},\"to\":{\"type\":\"git\",\"url\":\"file://$T/$x\"}}"; done | paste -sd,)]}" > reg.json
new a <<< '{ outputs = _: { v = "a"; }; }'; (cd a; git tag v0; echo 2 > f; git add .; git commit -qm a-2)
new c <<< '{ inputs.a.url = "a/v0"; outputs = { self, a }: { v = "c" + a.v; }; }'
mkdir -p b/sub; echo '{ inputs.a.url = "a"; inputs.c.url = "c"; outputs = { a, c, ... }: { v = "p" + a.v + c.v; }; }' > b/sub/flake.nix
new b <<< '{ inputs.a.url = "a"; inputs.c.url = "c"; inputs.c.inputs.a.follows = "a"; inputs.p.url = "path:./sub"; inputs.p.inputs.a.follows = "a"; outputs = { self, a, p, c }: { v = "b" + a.v + p.v + c.v; }; }'
(cd b; "$@" flake lock 2>/dev/null; git add .; git commit -qm b-2)
# one line for each input: its path, reference and the commit that it is locked to
cat > show.py <<'E2'
import json, subprocess, sys
lock = json.load(open("m/flake.lock"))
def walk(key, path):
    for name, to in sorted(lock["nodes"][key].get("inputs", {}).items()):
        at = path + [name]
        if isinstance(to, list):
            print("  %s -> %s" % ("/".join(at), "/".join(to)))
            continue
        node = lock["nodes"][to]
        ref, locked = node["original"], node["locked"]
        text = ref.get("id") or (ref.get("url") or ref["path"]).split("/")[-1]
        if "ref" in ref: text += "/" + ref["ref"]
        if "rev" in locked:
            text += " " + subprocess.check_output(["git", "-C", locked["url"][7:], "log", "-1", "--format=%s", locked["rev"]], text=True).strip()
        if "parent" in node: text += " in " + "/".join(node["parent"])
        print("  %s: %s%s" % ("/".join(at), text, "" if node.get("flake", True) else " (no flake)"))
        walk(to, at)
walk(lock["root"], [])
E2
mkdir m
commits=2
while IFS= read -r l; do
  case $l in
  '{'*) echo "$l"; echo "${l//DIR/$T}" > m/flake.nix ;;
  'commit a') echo "$l"; commits=$((commits + 1)); (cd a; echo $commits > f; git commit -qam a-$commits) ;;
  *) echo "\$ $l"; (cd m; "$@" $l 2>/dev/null) || echo failed; python3 -I show.py ;;
  esac
done <<'F'
{ inputs.b.url = "b"; outputs = i: { v = i.b.v; }; }
eval --raw .#v
flake lock
{ inputs.b.url = "b"; inputs.b.inputs.a.url = "a/v0"; outputs = i: { v = i.b.v; }; }
flake lock
{ inputs.b.url = "b"; inputs.b.inputs.p.inputs.c.url = "a"; outputs = i: { v = i.b.v; }; }
flake lock
{ inputs.b.url = "b"; inputs.b.inputs.p.inputs.q.follows = "b"; outputs = i: { v = i.b.v; }; }
flake lock
{ inputs.b.url = "b"; inputs.b.inputs.p.inputs.c.follows = "b/c"; outputs = i: { v = i.b.v; }; }
flake lock
eval --raw .#v
{ inputs.b.url = "b"; inputs.a.url = "a"; inputs.b.inputs.a.follows = "a"; outputs = i: { v = i.b.v; }; }
flake lock
{ inputs.b.url = "b"; inputs.a.url = "a"; outputs = i: { v = i.b.v; }; }
flake lock
commit a
flake update a
flake update b/a
flake update b/p/c
flake update
{ inputs.b.url = "b"; inputs.b.inputs.c.inputs.a.url = "a/v0"; inputs.c.follows = "b/c"; outputs = i: { v = i.b.v + i.c.v; }; }
eval --raw .#v
{ inputs.b.url = "b"; inputs.b.inputs.c.follows = "c"; inputs.c.url = "c"; inputs.c.inputs.a.follows = "b/a"; outputs = i: { v = i.b.v + i.c.v; }; }
eval --raw .#v
{ inputs.b.url = "b"; inputs.b.inputs.a.follows = ""; outputs = i: { v = 1; }; }
flake lock
{ inputs.b.url = "git+file://DIR/b?dir=sub"; outputs = i: { v = i.b.v; }; }
eval --raw .#v
{ inputs.b.url = "git+file://DIR/b"; inputs.b.inputs.a.inputs.x.url = "a"; outputs = i: { v = i.b.v; }; }
flake lock
{ inputs.b.url = "git+file://DIR/b"; inputs.b.flake = false; inputs.a.url = "a"; inputs.a.flake = false; outputs = i: { v = 1; }; }
flake update
F
