// "nfcxx nix-shell": its flags, which mean other things than those of "nfcxx nix", and what it evaluates. The shell itself is
// develop's (scripts/nfcxx-nix-develop.rb).
#include "shell.hpp"

#include "old.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>

bool commonFlag(const Str &a) {
  static const StrSet common{"--help", "-h", "--version", "--store", "--option", "--extra-experimental-features", "--experimental-features",
                             "--offline", "--refresh", "--print-build-logs", "-L", "--show-trace", "--verbose", "-v", "-vv", "-vvv", "--quiet",
                             "--system", "--max-jobs", "-j", "--cores", "--builders", "--keep-going", "-k", "--keep-failed", "-K", "--fallback",
                             "--no-substitute", "--substituters", "--extra-substituters", "--trusted-public-keys",
                             "--extra-trusted-public-keys", "--arg", "--argstr"};
  return common.count(a);
}
bool nixShellFlag(NixShell &s, const Str &a, const std::function<Str(const Str &)> &val) {
  if (a == "--packages" || a == "-p") s.packages = true;
  else if (a == "--expr" || a == "-E") s.exprs = true;
  else if (a == "--attr" || a == "-A") {
    if (!s.attr.empty()) throw Error("nix-shell requires a single derivation");
    s.attr = val(a);
  } else if (a == "--run" || a == "--command") s.command = val(a), s.run = a == "--run";
  else if (a == "--pure" || a == "--impure") s.pure = a == "--pure";
  else if (a == "-I" || a == "--include") s.include.push_back(val(a));
  else if (startsWith(a, "-I") && a.size() > 2) s.include.push_back(a.substr(2));
  else if (a == "-i" && !s.script.empty()) s.interpreter = val(a);
  else if (a == "--keep" || commonFlag(a)) return false;
  else if (!conf.flag(a, val)) throw Error("unrecognised flag '" + a + "' of nix-shell");
  return true;
}

// --- scripts ---
static Str readScript(const Str &f) {   // "" for what is none
  struct stat st;
  if (stat(f.c_str(), &st) < 0 || !S_ISREG(st.st_mode)) return "";
  Str t = readFile(f);
  return startsWith(t, "#!") ? t : "";
}
// what LINE has after "#! NAME"; nothing for another line
static std::optional<Str> interpreterLine(const Str &line, const Str &name) {
  if (!startsWith(line, "#!")) return {};
  size_t p = std::min(line.find_first_not_of(" \t", 2), line.size());
  if (line.compare(p, name.size(), name)) return {};
  Str r = line.substr(p + name.size());
  if (!r.empty() && r[0] != ' ' && r[0] != '\t') return {};
  return trim(r);
}
// a line in words, with a shell's quotes
static void shellWords(const Str &t, Strs &to) {
  Str w;
  bool in = false;
  char quote = 0;
  for (size_t i = 0; i < t.size(); i++) {
    char c = t[i];
    if (c == '\\' && quote != '\'' && i + 1 < t.size()) w += t[++i], in = true;
    else if (quote) {
      if (c == quote) quote = 0;
      else w += c;
    } else if (c == '"' || c == '\'') quote = c, in = true;
    else if (c == ' ' || c == '\t') {
      if (in) to.push_back(w);
      w.clear(), in = false;
    } else w += c, in = true;
  }
  if (quote) throw Error(Str("a line '#! nix-shell' of the script has no closing ") + quote);
  if (in) to.push_back(w);
}
void nixShellScript(NixShell &s, Strs &in) {
  if (in.size() < 2) return;
  Str t = readScript(in[1]);
  if (t.empty()) return;
  s.script = in[1], s.scriptArgs.assign(in.begin() + 2, in.end());
  in.resize(1);
  for (auto &l : splitStr(t, '\n'))
    if (auto a = interpreterLine(l, "nix-shell")) shellWords(*a, in);
}
Str nixShellCommand(const NixShell &s) {
  Str base = s.interpreter.substr(s.interpreter.rfind('/') + 1), r = "exec ";
  // perl starts what a script's first line names when that is not perl, unless it is called something else itself; ruby refuses such a file
  if (base == "perl") r += "-a PERL " + s.interpreter + " ";
  else if (base == "ruby") r += s.interpreter + " -e 'load($0 = ARGV.shift)' -- ";
  else r += s.interpreter + " ";
  r += shellQuote(s.script);
  for (auto &a : s.scriptArgs) r += " " + shellQuote(a);
  return r;
}
Str nixScript(Strs &in) {
  if (in.empty() || in[0].find('/') == Str::npos) return "";
  auto lines = splitStr(readScript(in[0]), '\n');
  Str t;
  bool found = false;
  for (size_t i = 1; i < lines.size() && !lines[i].empty() && strchr("#/%*-(@\\", lines[i][0]); i++)   // comments, right after the first line
    if (auto a = interpreterLine(lines[i], "nix")) t += *a + " ", found = true;
  if (!found) return "";
  // words with ``...`` as the only quotes, in which ``` stands for ``
  Strs r;
  Str w;
  bool inWord = false;
  for (size_t i = 0; i < t.size();) {
    if (!t.compare(i, 2, "``")) {
      if (inWord) r.push_back(w), w.clear();
      for (i += 2;;) {
        size_t e = t.find("``", i);
        if (e == Str::npos) throw Error("a line '#! nix' of '" + in[0] + "' has no closing ``");
        w.append(t, i, e - i);
        i = e + 2;
        if (i >= t.size() || t[i] != '`') break;
        w += "``", i++;
      }
      r.push_back(w), w.clear(), inWord = false;
    } else if (t[i] == ' ' || t[i] == '\t') {
      if (inWord) r.push_back(w);
      w.clear(), inWord = false, i++;
    } else {
      if (strchr("\"'`$\\|;<>()*[]{}~", t[i]) || (t[i] == '#' && !inWord))
        throw Error(Str("'") + t[i] + "' in a line '#! nix' of '" + in[0] + "' must be between ``");
      w += t[i++], inWord = true;
    }
  }
  Str dir = dirName(absPath(in[0]));
  r.insert(r.end(), in.begin(), in.end());
  in = r;
  return dir;
}

NixShellSource nixShellSource(const NixShell &s, const Strs &pos) {
  NixShellSource r;
  if (s.packages) {
    if (s.exprs) throw Error("nix-shell takes either '--packages' or '--expr'");
    Str list;
    for (auto &p : pos) list += " (" + p + "\n)";   // a line of its own: the expression may end with a comment
    r.expr = "{ ... }@args: let pkgs = import <nixpkgs> args; in with pkgs;\n(pkgs.runCommandCC or pkgs.runCommand) \"shell\" { buildInputs = [" + list + " ]; } \"\"";
    return r;
  }
  const Str single = "nix-shell requires a single derivation";
  if (s.exprs) {
    if (pos.empty()) throw Error("'--expr' needs an expression");
    if (pos.size() > 1) throw Error(single);
    r.expr = pos[0];
    return r;
  }
  Str f = pos.empty() ? "" : pos[0];
  if (pos.size() > 1) throw Error(single);
  if (!s.script.empty() && !f.empty() && f[0] != '/' && f[0] != '<' && f.find(':') == Str::npos) f = dirName(absPath(s.script)) + "/" + f;
  if (f.empty()) {
    f = exists("shell.nix") ? "shell.nix" : "default.nix";
    if (!exists(f)) throw Error("no argument specified and no 'shell.nix' or 'default.nix' file found in the working directory");
  }
  if (f.size() > 2 && f[0] == '<' && f.back() == '>') r.expr = "import " + f;
  else if (startsWith(f, "/nix/store/") && endsWith(f, ".drv")) r.drv = f;
  else if (f.find("://") != Str::npos || startsWith(f, "channel:") || startsWith(f, "flake:"))
    r.expr = "let d = " + urlFolder(f) + "; f = n: builtins.pathExists (d + n); in import (if f \"/shell.nix\" then d + \"/shell.nix\" else if "
             "f \"/default.nix\" then d else throw \"neither 'shell.nix' nor 'default.nix' found in '${toString d}'\")";
  else if (!exists(f)) throw Error("path '" + f + "' does not exist");
  else r.file = f;
  return r;
}

StrMap nixShellEnv(const NixShell &s, const StrMap &all, const Strs &keep) {
  if (!s.pure) return all;
  StrMap r;
  auto take = [&](const Str &k) {
    if (auto i = all.find(k); i != all.end()) r[k] = i->second;
  };
  for (auto *k : {"HOME", "USER", "LOGNAME", "PATH", "XDG_RUNTIME_DIR", "DISPLAY", "WAYLAND_DISPLAY", "WAYLAND_SOCKET", "TERM", "TZ", "PAGER", "SHLVL", "NIX_BUILD_SHELL",
                  "NIX_SHELL_PRESERVE_PROMPT", "http_proxy", "https_proxy", "ftp_proxy", "all_proxy", "no_proxy"}) take(k);
  for (auto &k : keep) take(k);
  return r;
}
