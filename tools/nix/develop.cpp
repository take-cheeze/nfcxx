// nix develop and print-dev-env: the environment that a derivation's builder would have, for an interactive shell.
#include "develop.hpp"

#include <algorithm>

#include <unistd.h>

#include "build.hpp"

// Runs as the builder of a copy of the derivation: sources stdenv's setup and writes the variables and functions as JSON.
// Only bash builtins: nothing else is certain to be on the PATH.
static const Str dumpScript = R"SH(if [[ -n ${NIX_ATTRS_SH_FILE-} && -e $NIX_ATTRS_SH_FILE ]]; then source "$NIX_ATTRS_SH_FILE"; fi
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
)SH";

DevEnv devEnv(const Str &drvPath) {
  Derivation d = store.readDrv(drvPath);
  if (baseName(d.builder) != "bash") throw Error("'nix develop' only works on derivations that use 'bash' as their builder");
  DevEnv r;
  for (auto &[k, o] : d.outputs) r.oldOutputs[k] = o.path;
  r.bash = d.builder;
  Str script = store.addText("nfcxx-get-env.sh", dumpScript, {});
  d.args = {script};
  d.inputSrcs.insert(script);
  d.name += "-env";
  if (d.env.count("name")) d.env["name"] = d.name;
  for (auto *k : {"allowedReferences", "allowedRequisites", "disallowedReferences", "disallowedRequisites"}) d.env.erase(k);
  if (d.env.count("__json")) {
    Json j = Json::parse(d.env["__json"]);
    j["name"] = d.name;
    j.o.erase("outputChecks");
    for (auto *k : {"outputHash", "outputHashAlgo", "outputHashMode"}) j.o.erase(k);
    d.env["__json"] = j.dump();
  }
  for (auto *k : {"outputHash", "outputHashAlgo", "outputHashMode"}) d.env.erase(k);
  store.fillOutputs(d);
  Str p = store.addDerivation(d);
  StrSet want;
  for (auto &[k, o] : d.outputs) want.insert(p + "!" + k), r.outputs[k] = o.path;
  realise(want);
  Str text;
  for (auto &[k, o] : d.outputs)
    if (Str t = readFile(o.path); !t.empty()) r.path = o.path, text = t;
  r.json = Json::parse(text);
  return r;
}

Str devScript(const DevEnv &e, bool redirectOutputs) {
  static const StrSet ignore{"BASHOPTS", "HOME", "HOSTNAME", "NIX_BUILD_TOP", "NIX_ENFORCE_PURITY", "NIX_LOG_FD", "NIX_REMOTE", "PPID", "SHELL", "SHELLOPTS", "SHLVL",
                             "SSL_CERT_FILE", "NIX_SSL_CERT_FILE", "TEMP", "TEMPDIR", "TERM", "TMP", "TMPDIR", "TZ", "UID", "EUID", "PWD", "OLDPWD", "NIX_ATTRS_JSON_FILE", "NIX_ATTRS_SH_FILE"};
  static const Strs saved{"PATH", "XDG_DATA_DIRS"};
  Str o = "unset shellHook\n";
  for (auto &v : saved) o += v + "=${" + v + ":-}\nnfcxx_saved_" + v + "=\"$" + v + "\"\n";
  for (auto &[k, v] : e.json.get("variables")->o) {
    if (ignore.count(k)) continue;
    const Str &t = v.str("type");
    auto &x = *v.get("value");
    if (t == "array" || t == "associative") {
      o += Str("declare ") + (t == "array" ? "-a " : "-A ") + k + "=(";
      for (auto &y : x.a) o += shellQuote(y.s) + " ";
      for (auto &[n, y] : x.o) o += "[" + shellQuote(n) + "]=" + shellQuote(y.s) + " ";
      o += ")\n";
    } else {
      o += k + "=" + shellQuote(x.s) + "\n";
      if (t == "exported") o += "export " + k + "\n";
    }
  }
  for (auto &[k, v] : e.json.get("bashFunctions")->o) o += k + " ()\n{" + v.s + "}\n";
  for (auto &v : saved) o += v + "=\"$" + v + "${nfcxx_saved_" + v + ":+:$nfcxx_saved_" + v + "}\"\n";
  o += "export NIX_BUILD_TOP=\"$(mktemp -d -t nix-shell.XXXXXX)\"\n";
  for (auto *v : {"TMP", "TMPDIR", "TEMP", "TEMPDIR"}) o += Str("export ") + v + "=\"$NIX_BUILD_TOP\"\n";
  if (auto *s = e.json.get("structuredAttrs")) {
    for (auto &[k, v] : s->o) o += "printf %s " + shellQuote(v.s) + " > \"$NIX_BUILD_TOP/" + k + "\"\n";
    o += "export NIX_ATTRS_JSON_FILE=\"$NIX_BUILD_TOP/.attrs.json\" NIX_ATTRS_SH_FILE=\"$NIX_BUILD_TOP/.attrs.sh\"\n";
  }
  if (redirectOutputs)
    for (auto &[k, p] : e.outputs) o = replaceAll(o, p, absPath("outputs/" + k));
  // the hook is the last thing: it may replace the shell
  return o + "eval \"${shellHook:-}\"\n";
}
