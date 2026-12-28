#!/usr/bin/env bash
# Check that remote_transport.h / remote_transport.cpp here are byte for byte the files at the commit PIN names (onnxsim's
# tools/onnx-remote). With ONNXSIM_DIR (an onnxsim checkout holding that commit) git reads them from it; else they are fetched
# from GitHub (raw.githubusercontent.com, or with git where that host does not answer). To move the pin: copy the files from the new commit and update PIN.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
commit=$(awk '$1 == "commit" { print $2 }' "$here/PIN")
repo=$(awk '$1 == "repository" { print $2 }' "$here/PIN")
path=$(awk '$1 == "path" { print $2 }' "$here/PIN")
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
with_git() {
  [ -d "$tmp/git" ] || { git init -q --bare "$tmp/git" && git -C "$tmp/git" fetch -q --depth 1 --filter=blob:none "$repo" "$commit"; }
  # (the one file, which the filter left out)
  git -C "$tmp/git" -c remote.origin.url="$repo" -c remote.origin.promisor=true show "$commit:$path/$1" > "$tmp/$1"
}
for f in $(awk '$1 == "files" { $1 = ""; print }' "$here/PIN"); do
  if [ -n "${ONNXSIM_DIR:-}" ]; then
    git -C "$ONNXSIM_DIR" show "$commit:$path/$f" > "$tmp/$f"
  else
    curl -fsSL --retry 5 "${repo/github.com/raw.githubusercontent.com}/$commit/$path/$f" -o "$tmp/$f" || with_git "$f"
  fi
  if cmp -s "$tmp/$f" "$here/$f"; then echo "ok   $f = $commit"; else echo "FAIL $f differs from $commit:$path/$f"; exit 1; fi
done
