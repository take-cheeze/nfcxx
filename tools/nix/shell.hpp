// The command line of "nfcxx nix-shell" (docs/notes/nix.md, "nix-shell").
#pragma once
#include "util.hpp"

struct NixShell {
  bool packages = false, exprs = false, pure = false;
  bool run = false;            // COMMAND is from --run: without a terminal of its own
  std::optional<Str> command;
  Str attr;
  Strs include;                // -I
};
// Takes the flag A, whose values come from VAL. False: it is one of those that all commands have; an error for others.
bool nixShellFlag(NixShell &s, const Str &a, const std::function<Str(const Str &)> &val);
// What to evaluate for the arguments POS: an expression, a file, or a derivation in the store
struct NixShellSource {
  std::optional<Str> expr, file;
  Str drv;
};
NixShellSource nixShellSource(const NixShell &s, const Strs &pos);
// The variables of ALL that the shell starts with: its PATH is there for the shell's own start, --pure drops it then
StrMap nixShellEnv(const NixShell &s, const StrMap &all, const Strs &keep);
