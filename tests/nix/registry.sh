#!/usr/bin/env bash
# registry.sh TOOL...: registries, --inputs-from, --override-flake, other lock files, and "flake clone", for tests/nix/run.sh.
# registry.expected is what stock Nix 2.34.6 does (registry.sh nix --store DIR). Run in a new, empty directory; HOME is made in it.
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
new a <<< '{ outputs = _: { v = "a1"; }; }'; git -C a tag v1; sed -i s/a1/a2/ a/flake.nix; git -C a commit -qam a-2
new z <<< '{ outputs = _: { v = "z"; }; }'
new b <<< '{ inputs.a.url = "a/v1"; outputs = { self, a }: { v = "b" + a.v; }; }'
mkdir -p u d/sub; echo '{ inputs.t.url = "a"; outputs = _: { v = "sub"; }; }' > d/sub/flake.nix; new d <<< '{ inputs.s.url = "path:./sub"; outputs = _: { v = "top"; }; }'
(cd b; "$@" flake lock 2>/dev/null; git add .; git commit -qm b-2)
new c <<< '{ inputs.b.url = "b"; inputs.x.url = "a"; inputs.y.follows = "b/a"; inputs.r = { url = "b"; flake = false; };
  inputs.d.url = "git+file:../d?dir=sub"; inputs.e.follows = "y"; outputs = i: { v = "c" + i.b.v; }; }'
sed -i "s|git+file:../d|git+file://$T/d|" c/flake.nix; (cd c; "$@" flake lock 2>/dev/null; git add .; git commit -qm c-2)
echo '{ inputs.a.url = "a"; outputs = i: { v = i.a.v; }; }' > u/flake.nix
R=h/.config/nix/registry.json
plain() { sed -E "s|$T|DIR|g; s/[0-9a-f]{40}/REV/g; s/(lastModified\"?[=:] ?)[0-9]+/\1TIME/g"; }
commit=$(git -C a rev-parse HEAD)
while IFS= read -r l; do
  case $l in
  '') continue ;;
  '! '*) echo "$l"; eval "${l#! }" 2>&1 | plain ;;
  *) echo "\$ $l"; l=${l//DIR/$T}; "$@" ${l//REV/$commit} 2>/dev/null > out || echo failed; plain < out; [ -z "$(tail -c1 out)" ] || echo ;;
  esac
done <<'F'
registry list
eval --raw --inputs-from ./c b#v
eval --raw --inputs-from ./c x#v
eval --raw --inputs-from ./c y#v
eval --raw --inputs-from ./c e#v
eval --raw --no-write-lock-file --inputs-from ./c d#v
eval --raw --inputs-from ./c a#v
eval --raw --inputs-from ./c nope#v
eval --raw --inputs-from ./nope a#v
eval --raw --inputs-from ./c --inputs-from x x#v
eval --raw --inputs-from x --inputs-from ./c x#v
eval --raw --inputs-from ./b --override-flake a ./z a#v
eval --raw --override-flake a ./z --override-flake a ./b a#v
eval --raw --override-flake q a --override-flake a ./z q#v
eval --raw --override-flake q r --override-flake r q q#v
eval --raw --override-flake a a#v ./nope
eval --raw --override-flake a ./z --override-input a a ./u#v
eval --raw --no-use-registries a#v
eval --raw --no-registries --override-flake a ./z a#v
eval --raw --no-use-registries ./u#v
eval --raw --no-use-registries ./z#v
eval --raw --option use-registries false a#v
! ls u
eval --raw --no-write-lock-file --inputs-from ./b ./u#v
eval --raw --no-write-lock-file --override-flake a ./z ./u#v
eval --raw --no-write-lock-file --override-flake git+file://DIR/a ./z ./u#v

registry add a DIR/z
registry list
eval --raw a#v
eval --raw --no-write-lock-file ./u#v
eval --raw --override-input a a ./u#v
eval --raw --impure --expr (builtins.getFlake"a").v
eval --raw --impure --expr (import(builtins.fetchTree"flake:a"+"/flake.nix")).outputs{}
registry add a ./z
registry add g github:o/r/main
registry add t https://example.org/x.tar.gz
registry add f https://example.org/x
registry add d git+file://DIR/d?dir=sub
registry add i a/v1
registry add v/v1 g
registry add git+file://DIR/a git+file://DIR/b
registry add github:x/y github:z/w
! cat h/.config/nix/registry.json
registry resolve a g g/x g/REV i i/v2 v/v1 github:x/y github:x/y/main b/v2 gitlab:q/r/x
registry resolve flake:d?dir=other d/v1
registry resolve v
registry resolve a/v1
registry resolve t/v1
registry resolve f/REV
registry resolve g/v1/REV
registry resolve
eval --raw --no-write-lock-file d#v
eval --raw git+file://DIR/a#v
registry remove a
registry remove a
registry remove git+file://DIR/a
registry remove github:x/y
registry remove v
registry list
registry pin a
! git -C a commit -q --allow-empty -m a-3
registry pin a
registry pin z DIR/z
registry pin git+file://DIR/d?dir=sub
registry pin nope
! cat h/.config/nix/registry.json
eval --raw a#v
eval --raw a/v1#v
registry add --registry DIR/my.json a DIR/z
registry pin --registry DIR/my.json b
registry remove --registry DIR/my.json a
! cat my.json
registry add a
registry add a b c
registry pin
registry remove
registry nope
registry
! echo '{"version":1}' > h/.config/nix/registry.json
eval --raw a#v
! echo '{' > h/.config/nix/registry.json
eval --raw a#v
! echo '{"version":2,"flakes":[{"exact":true,"from":{"type":"indirect","id":"q"},"to":{"type":"indirect","id":"a"}}]}' > h/.config/nix/registry.json
registry resolve q
registry resolve q/v1
registry add z a
! cat h/.config/nix/registry.json

flake lock ./u --output-lock-file 1.lock
! ls u; cat 1.lock
! sed -i s/a2/a3/ a/flake.nix; git -C a commit -qam a-4
eval --raw ./u#v --reference-lock-file 1.lock
eval --raw ./u#v --reference-lock-file 1.lock --output-lock-file 2.lock
! ls u; cmp 1.lock 2.lock
flake update --flake ./u --reference-lock-file 1.lock --output-lock-file 3.lock
! ls u; cmp -s 1.lock 3.lock || echo differ
eval --raw ./u#v --reference-lock-file 3.lock --no-update-lock-file
eval --raw ./u#v --reference-lock-file nope.lock --no-update-lock-file
eval --raw ./u#v --output-lock-file 4.lock --no-write-lock-file
eval --raw ./u#v --output-lock-file 4.lock --override-input a ./z
! ls u *.lock
flake lock ./b --output-lock-file 5.lock
! cmp 5.lock b/flake.lock
flake lock ./b --output-lock-file 5.lock --commit-lock-file
flake lock ./u --override-input a ./z --output-lock-file 6.lock
! cat 6.lock
flake lock ./c --override-input y ./z --output-lock-file 7.lock
! diff c/flake.lock 7.lock
flake lock ./d --override-input s ./z --output-lock-file 8.lock
! cat 8.lock
flake lock ./d --override-input s/t ./z --output-lock-file 8.lock
! cat 8.lock
flake lock ./u --override-input a ./z
! grep url u/flake.lock
eval --raw ./u#v --reference-lock-file 1.lock
eval --raw ./u#v --reference-lock-file nope.lock
! grep url u/flake.lock

flake clone a --dest c1
! git -C c1 log --format=%s; git -C c1 remote get-url origin
flake clone a --dest c1
! mkdir empty
flake clone git+file://DIR/b?ref=main -f empty
! git -C empty status -sb
flake clone a/REV --dest c2
flake clone a/nope --dest c2
flake clone path:DIR/z --dest c3
! ls c3; [ -w c3/flake.nix ] && echo writable
flake clone a
flake prefetch-inputs ./c
flake prefetch-inputs ./nope
F
