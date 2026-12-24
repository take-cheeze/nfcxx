// "nfcxx nix-shell": its flags, which mean other things than those of "nfcxx nix", and what it evaluates. The shell itself is
// develop's (scripts/nfcxx-nix-develop.rb).
#include "shell.hpp"

#include <unistd.h>

bool nixShellFlag(NixShell &s, const Str &a, const std::function<Str(const Str &)> &val) {
  static const StrSet common{"--help", "-h", "--version", "--store", "--option", "--extra-experimental-features", "--experimental-features", "--offline", "--refresh",
                             "--print-build-logs", "-L", "--show-trace", "--verbose", "-v", "-vv", "-vvv", "--quiet", "--system", "--max-jobs", "-j", "--cores", "--keep-going",
                             "-k", "--keep-failed", "-K", "--fallback", "--no-substitute", "--substituters", "--extra-substituters", "--trusted-public-keys",
                             "--extra-trusted-public-keys", "--arg", "--argstr", "--keep"};
  if (a == "--packages" || a == "-p") s.packages = true;
  else if (a == "--expr" || a == "-E") s.exprs = true;
  else if (a == "--attr" || a == "-A") {
    if (!s.attr.empty()) throw Error("nix-shell requires a single derivation");
    s.attr = val(a);
  } else if (a == "--run" || a == "--command") s.command = val(a), s.run = a == "--run";
  else if (a == "--pure" || a == "--impure") s.pure = a == "--pure";
  else if (a == "-I" || a == "--include") s.include.push_back(val(a));
  else if (startsWith(a, "-I") && a.size() > 2) s.include.push_back(a.substr(2));
  else if (a == "-i") throw Error("nix-shell as the interpreter of a script ('-i') is not implemented in nfcxx nix (docs/notes/nix.md)");
  else if (common.count(a)) return false;
  else throw Error("unrecognised flag '" + a + "' of nix-shell");
  return true;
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
  if (exists(f) && !isDir(f + "/.") && startsWith(readFile(f), "#!"))
    throw Error("nix-shell as the interpreter of a script ('" + f + "') is not implemented in nfcxx nix (docs/notes/nix.md)");
  if (pos.size() > 1) throw Error(single);
  if (f.empty()) {
    f = exists("shell.nix") ? "shell.nix" : "default.nix";
    if (!exists(f)) throw Error("no argument specified and no 'shell.nix' or 'default.nix' file found in the working directory");
  }
  if (f.size() > 2 && f[0] == '<' && f.back() == '>') r.expr = "import " + f;
  else if (startsWith(f, "/nix/store/") && endsWith(f, ".drv")) r.drv = f;
  else if (f.find("://") != Str::npos || startsWith(f, "channel:") || startsWith(f, "flake:"))
    throw Error("nix-shell of the URL '" + f + "' is not implemented in nfcxx nix: use -E 'import (fetchTarball \"URL\") { }'");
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
