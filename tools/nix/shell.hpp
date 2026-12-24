// The command line of "nfcxx nix-shell" (docs/notes/nix.md, "nix-shell").
#pragma once
#include "util.hpp"

struct NixShell {
  bool packages = false, exprs = false, pure = false;
  bool run = false;            // COMMAND is from --run: without a terminal of its own
  std::optional<Str> command;
  Str attr;
  Strs include;                // -I
  Str script, interpreter;     // of "#! nix-shell -i INTERPRETER", with the script's arguments
  Strs scriptArgs;
};
bool commonFlag(const Str &a);   // one that nix-shell and the other commands from before "nix" share with "nix"
// Takes the flag A, whose values come from VAL. False: it is one of those that all commands have; an error for others.
bool nixShellFlag(NixShell &s, const Str &a, const std::function<Str(const Str &)> &val);
// IN is "nix-shell SCRIPT ARGS...", as the kernel calls the interpreter of a script: then it becomes the arguments that the script has
// in its lines "#! nix-shell ..."
void nixShellScript(NixShell &s, Strs &in);
Str nixShellCommand(const NixShell &s);   // that starts the script
// The same for "SCRIPT ARGS..." with lines "#! nix ...": those arguments, then the script and its own. Returns the script's folder, which
// relative paths in it are from, or "" for what is no such script.
Str nixScript(Strs &in);
// What to evaluate for the arguments POS: an expression, a file, or a derivation in the store
struct NixShellSource {
  std::optional<Str> expr, file;
  Str drv;
};
NixShellSource nixShellSource(const NixShell &s, const Strs &pos);
// The variables of ALL that the shell starts with: its PATH is there for the shell's own start, --pure drops it then
StrMap nixShellEnv(const NixShell &s, const StrMap &all, const Strs &keep);
