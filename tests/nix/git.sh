#!/usr/bin/env bash
# The options of Git inputs (docs/notes/nix.md, "Git"): tests/nix/git.sh NIX... prints what each gives. Run it in a new directory:
# it makes repositories there. git.expected is what stock Nix prints (git.sh nix --store DIR), but for the cases named in run.sh.
here=$(cd "$(dirname "$0")" && pwd); d=$PWD
export GIT_CONFIG_GLOBAL=$d/gitconfig GIT_CONFIG_NOSYSTEM=1 NIX_CONFIG="experimental-features = nix-command flakes verified-fetches
substituters ="
export GIT_AUTHOR_DATE='2024-01-02T03:04:05Z' GIT_COMMITTER_DATE='2024-01-02T03:04:05Z'
cat > gitconfig <<'F'
[init]
  defaultBranch = main
[user]
  name = t
  email = t@example.org
[protocol "file"]
  allow = always
[credential]
  helper = "!f() { echo username=u; echo password=p; }; f"
F
for i in 1 2; do ssh-keygen -q -t ed25519 -N '' -C '' -f key$i; done
key1=$(cut -d' ' -f2 key1.pub) key2=$(cut -d' ' -f2 key2.pub)
bare() { git clone -q --bare $1 $1.git 2>/dev/null; git -C $1.git update-server-info; }

mkdir deep sub main objects
(cd deep; git init -q; echo deep > deep.txt; git add .; git commit -qm 1); bare deep
(cd sub; git init -q; echo sub > sub.txt; echo '*.txt text eol=crlf export-ignore' > .gitattributes
  git submodule -q add ../deep.git deep; git add .; git commit -qm 1) 2>/dev/null; bare sub
echo big > big; oid=$(sha256sum big | cut -d' ' -f1); mv big objects/$oid
cd main; git init -q
cat > .gitattributes <<'F'
secret export-ignore
inside/** export-ignore
folder export-ignore
slash/ export-ignore
link export-ignore
subst export-subst
*.crlf text eol=crlf
*.big filter=lfs diff=lfs merge=lfs -text
F
mkdir inside folder slash rules; echo 1 | tee secret inside/f folder/f slash/f rules/drop > rules/keep
printf '* export-ignore\nkeep -export-ignore\n' > rules/.gitattributes
ln -s folder link; echo '$Format:%H$' > subst; printf 'a\nb\n' > text.crlf
printf 'version https://git-lfs.github.com/spec/v1\noid sha256:%s\nsize 4\n' $oid | tee file.big > run.big; chmod +x run.big
git submodule -q add ../sub.git sub 2>/dev/null; git submodule -q update --init --recursive
mkdir -p .git/lfs/objects/${oid:0:2}/${oid:2:2}; cp ../objects/$oid .git/lfs/objects/${oid:0:2}/${oid:2:2}/
git add . 2>/dev/null; git commit -qm unsigned; unsigned=$(git rev-parse HEAD)
git -c gpg.format=ssh -c user.signingKey=$d/key1 commit -q --allow-empty -S -m signed; signed=$(git rev-parse HEAD)
git checkout -q --detach; echo > other; git add other; git commit -qm other; other=$(git rev-parse HEAD); git update-ref refs/other/x HEAD
git checkout -q main; cd ..
publish() { git -C $d/main.git fetch -q ../main '+refs/heads/*:refs/heads/*' '+refs/other/*:refs/other/*'; git -C $d/main.git update-server-info; }
git init -q --bare main.git; publish

ruby $here/lfs-server.rb $d port >/dev/null 2>&1 & server=$!; trap 'kill $server' EXIT
for ((i = 0; i < 100; i++)); do [ -e port ] && break; sleep 0.05; done
web=http://127.0.0.1:$(cat port)

names=(-e "s,$web,WEB,g" -e "s/$unsigned/UNSIGNED/g" -e "s/$signed/SIGNED/g" -e "s/$other/OTHER/g" -e "s,$key1,KEY1,g" -e "s,$key2,KEY2,g"
  -e "s,${key1//+/%2B},KEY1,g" -e "s,${key2//+/%2B},KEY2,g" -e "s,$d,DIR,g")
# what the command prints, or the last error. Stock Nix remembers hashes by the commit alone, so each case has a new cache.
say() {
  local out; out=$(mktemp -d $d/cache.XXXXXX)
  XDG_CACHE_HOME=$out "$@" 2>$out/err || grep '^ *error: .' $out/err | tail -1 | sed 's/^ *//; s/ failed: .*/ failed/'
  echo
}
fetch() {   # FUNCTION ATTRIBUTES
  local type=; [ $1 = fetchTree ] && type='type = "git";'
  { echo "== $1 $2"
    say $NIX eval --impure --raw --expr "let f = builtins.$1 { $type $2 };
      list = d: builtins.concatStringsSep \" \" (builtins.attrValues (builtins.mapAttrs (n: t: n + (if t == \"directory\" then \"(\" + list (d + \"/\${n}\") + \")\" else if t == \"regular\" then \":\" + builtins.substring 0 4 (builtins.hashFile \"sha256\" (d + \"/\${n}\")) else \"@\")) (builtins.readDir d)));
      in \"\${f.narHash} \${builtins.substring 33 99 (baseNameOf f.outPath)} \${toString f.revCount or \"-\"} \${toString f.submodules}\n\${list \"\${f}\"}\""
  } | sed "${names[@]}"
}
NIX="$*"
# cases that only read run four at a time: "later COMMAND" keeps the output, "together" prints all in order
k=0
later() { while [ $(jobs -rp | wc -l) -gt 4 ]; do wait -n; done; k=$((k + 1)); "$@" > out.$k 2>&1 & js+=($!); }   # the server is a job too
together() { wait "${js[@]}"; js=(); for ((i = 1; i <= k; i++)); do cat out.$i; done; k=0; }
main="url = \"$web/main.git\";" at="url = \"file://$d/main\"; rev = \"$signed\";"
for f in fetchGit fetchTree; do
  for o in "" "exportIgnore = true;" "exportIgnore = false;" "submodules = true;" "submodules = true; exportIgnore = true;" "shallow = false;" \
      "lfs = true;" "lfs = true; exportIgnore = false;" "name = \"other-name\";" "ref = \"main\"; rev = \"$other\"; allRefs = true;" "ref = \"refs/other/x\";" \
      "unknown = 1;" "lfs = 1;" "publicKey = \"$key1\";" "publicKey = \"$key2\";" "rev = \"$unsigned\"; publicKey = \"$key1\";" \
      "publicKeys = [ { type = \"ssh-ed25519\"; key = \"$key2\"; } { type = \"ssh-ed25519\"; key = \"$key1\"; } ];" \
      "verifyCommit = true;" "verifyCommit = false; publicKey = \"$key2\";" "keytype = \"ssh-rsa\"; publicKey = \"$key1\";"; do later fetch $f "$main $o"; done
  for o in "" "exportIgnore = true;"; do later fetch $f "$at $o"; done
done
later fetch fetchGit "url = \"$web/private/main.git\";"; later fetch fetchGit "url = \"$web/plain/main.git\";"

prefetch() {
  local r=$1
  { echo "== prefetch $r"; say $NIX flake prefetch --json "git+$web/main.git$r" | python3 -c '
import json, sys
t = sys.stdin.read()
try: d = json.loads(t); print(json.dumps({k: d.get(k) for k in ("hash", "locked")}, sort_keys=True))
except ValueError: print(t.strip())'
    say $NIX eval --raw --expr "builtins.flakeRefToString (builtins.parseFlakeRef \"git+file:///r$r\")"; } | sed "${names[@]}"
}
for r in "" "?exportIgnore=1" "?submodules=1" "?submodules=0" "?lfs=1" "?allRefs=1&rev=$other" "?shallow=1" "?verifyCommit=1&publicKey=$key1" "?publicKey=$key2"; do later prefetch "$r"; done
together

echo "== references"
for r in "?name=x" "?verifyCommit=0&publicKey=k" "?lfs=0&shallow=0" "?ref=a&submodules=1&dir=b"; do say $NIX eval --raw --expr "builtins.flakeRefToString (builtins.parseFlakeRef \"git+file:///r$r\")"; done

if [ -n "${MORE:-}" ]; then   # not in stock Nix 2.34.6: it cannot do these, and fetches the last one
  echo "== more"
  git init -q local; git -C local update-index --add --cacheinfo 160000,$(git -C deep rev-parse HEAD),deep
  git config -f local/.gitmodules submodule.deep.path deep; git config -f local/.gitmodules submodule.deep.url file://$d/deep.git
  git -C local add .gitmodules; git -C local commit -qm 1; bare local
  fetch fetchGit "$at submodules = true;"; fetch fetchGit "$at lfs = true;"; fetch fetchGit "url = \"$web/private/main.git\"; lfs = true;"
  fetch fetchTree "url = \"$web/plain/main.git\";"
  mkdir bin; cat > bin/ssh <<F
#!/bin/sh
for c; do :; done
case \$c in
git-lfs-authenticate*) echo "\$c" > $d/asked; echo '{"href": "$web/private/main.git/info/lfs", "header": {"Authorization": "Basic dTpw"}}' ;;
*) exec sh -c "\$c" ;;
esac
F
  chmod +x bin/ssh; PATH=$d/bin:$PATH fetch fetchGit "url = \"ssh://git@example.org$d/main.git\"; lfs = true; submodules = true;"; sed "s,${d#/},DIR," asked
  fetch fetchTree "url = \"$web/local.git\"; submodules = true;"
fi

# inputs.self
n=0
for i in "" "inputs.self.submodules = true;" "inputs.self.lfs = true;" "inputs.self = { submodules = true; lfs = true; };" "inputs.self.submodules = false;" \
    "inputs.self.other = true;" "inputs.self.url = \"x\";" "inputs.self.submodules = 1;" "inputs.self.follows = \"x\";"; do
  (cd main; echo "{ $i outputs = i: { sub = builtins.attrNames (builtins.readDir (i.self + \"/sub\")); big = builtins.readFile (i.self + \"/run.big\"); on = i.self.submodules; }; }" > flake.nix
    git add flake.nix; git commit -qm flake; publish)
  rev=$(git -C main rev-parse HEAD) user=user$((n += 1)); mkdir $user
  echo "{ inputs.main.url = \"git+$web/main.git\"; outputs = i: { inherit (i.main) sub big; }; }" > $user/flake.nix
  { echo "== flake $i"
    for a in "#sub" "#big" "#on" "?submodules=1#sub" "?submodules=0#sub" "?exportIgnore=1#on"; do echo "$a: $(say $NIX eval --refresh --json "git+$web/main.git$a")"; done
    echo "as an input: $(say $NIX eval --refresh --json "path:$d/$user#sub")"; say $NIX flake lock --refresh path:$d/$user
    python3 -c 'import json, sys; print(json.dumps(json.load(open(sys.argv[1] + "/flake.lock"))["nodes"]["main"], sort_keys=True))' $user 2>/dev/null
  } | sed "${names[@]}" -e "s/$rev/HEAD/g"
done
