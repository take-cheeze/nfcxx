# "nfcxx nix develop" (scripts/nfcxx-nix-develop.rb): runs as the builder of a copy of the derivation, sources stdenv's setup
# and writes the variables and functions as JSON. Only bash builtins: nothing else is certain to be on the PATH.
if [[ -n ${NIX_ATTRS_SH_FILE-} && -e $NIX_ATTRS_SH_FILE ]]; then source "$NIX_ATTRS_SH_FILE"; fi
export IN_NIX_SHELL=impure
export dontAddDisableDepTrack=1
if [[ -n ${stdenv-} ]]; then source "$stdenv/setup"; fi
set +eu
__nfc_quote() {
  local s=$1
  s=${s//\\/\\\\}
  s=${s//\"/\\\"}
  s=${s//$'\n'/\\n}
  s=${s//$'\r'/\\r}
  s=${s//$'\t'/\\t}
  if [[ $s == *[$'\x01'-$'\x1f']* ]]; then
    local LC_ALL=C i c h
    for ((i = 1; i < 32; i++)); do
      printf -v h '%02x' "$i"
      printf -v c "\\x$h"
      s=${s//"$c"/\\u00$h}
    done
  fi
  printf '"%s"' "$s"
}
__nfc_dump() {
  local __n __d __f __k __c __names= __s=
  # nixpkgs' plain bash has no compgen; a line of a value that looks like a declaration is sorted out below
  while IFS= read -r __c; do
    [[ $__c =~ ^declare\ -[a-zA-Z-]+\ ([a-zA-Z_][a-zA-Z0-9_]*)(=|$) ]] && __names+=${BASH_REMATCH[1]}$'\n'
  done < <(declare -p)
  __f=$'\n'
  __c=$__names __names=
  while IFS= read -r __n; do
    [[ $__f == *$'\n'"$__n"$'\n'* ]] || __f+=$__n$'\n' __names+=$__n$'\n'
  done <<< "$__c"
  printf '{"bashFunctions":{'
  while IFS= read -r __n; do
    __n=${__n#declare -* }
    [[ $__n == __nfc_* ]] && continue
    __d=$(declare -f "$__n")
    printf '%s' "$__s"; __s=,
    __nfc_quote "$__n"; printf ':'; __d=${__d#*$'\n{'}; __nfc_quote "${__d%\}}"
  done < <(declare -F)
  printf '},"variables":{'
  __s=
  while IFS= read -r __n; do
    case $__n in ''|__n|__d|__f|__k|__s|__c|__names|__nfc_*|_|BASH*|FUNCNAME|DIRSTACK|GROUPS|PIPESTATUS|COMP_*|LINENO|RANDOM|SRANDOM|SECONDS|EPOCH*|HISTCMD|OPTIND|OPTERR|HOSTNAME|PWD|SHLVL) continue ;; esac
    __d=$(declare -p "$__n" 2>/dev/null) || continue
    [[ $__d == "declare -"*=* ]] || continue
    __f=${__d#declare -}; __f=${__f%% *}
    [[ $__f == *r* || $__f == *n* ]] && continue
    printf '%s' "$__s"; __s=,
    __nfc_quote "$__n"
    if [[ $__f == *A* ]]; then
      local -n __r=$__n
      printf ':{"type":"associative","value":{'
      __d=
      for __k in "${!__r[@]}"; do printf '%s' "$__d"; __d=,; __nfc_quote "$__k"; printf ':'; __nfc_quote "${__r[$__k]}"; done
      printf '}}'
      unset -n __r
    elif [[ $__f == *a* ]]; then
      local -n __r=$__n
      printf ':{"type":"array","value":['
      __d=
      for __k in "${__r[@]}"; do printf '%s' "$__d"; __d=,; __nfc_quote "$__k"; done
      printf ']}'
      unset -n __r
    else
      [[ $__f == *x* ]] && printf ':{"type":"exported","value":' || printf ':{"type":"var","value":'
      __nfc_quote "${!__n}"
      printf '}'
    fi
  done <<< "$__names"
  printf '}'
  if [[ -n ${NIX_ATTRS_JSON_FILE-} && -e ${NIX_ATTRS_JSON_FILE-} ]]; then
    printf ',"structuredAttrs":{".attrs.json":'; __nfc_quote "$(<"$NIX_ATTRS_JSON_FILE")"
    printf ',".attrs.sh":'; __nfc_quote "$(<"$NIX_ATTRS_SH_FILE")"; printf '}'
  fi
  printf '}'
}
if [[ $(declare -p outputs 2>/dev/null) == "declare -A"* ]]; then
  for __nfc_o in "${!outputs[@]}"; do __nfc_outs+=("${outputs[$__nfc_o]}"); done
else
  for __nfc_o in ${outputs:-out}; do __nfc_outs+=("${!__nfc_o}"); done
fi
__nfc_dump > "${__nfc_outs[0]}"   # one output: two that name each other would be a cycle
for __nfc_o in "${__nfc_outs[@]:1}"; do : > "$__nfc_o"; done
