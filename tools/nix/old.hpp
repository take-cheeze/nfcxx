// The commands from before "nix": nix-build, nix-instantiate, nix-prefetch-url, nix-collect-garbage (old.cpp) and nix-store
// (nixstore.cpp), as far as they are thin fronts of what the others do (docs/notes/nix.md, "The old commands").
#pragma once
#include "eval.hpp"

struct OldOpts {
  Strs attrs, include;
  bool exprs = false, check = false, dryRun = false, noLink = false;
  Str link = "result", root;                                                                         // -o, --add-root
  bool eval = false, strict = false, json = false, raw = false, readWrite = false, findFile = false;   // nix-instantiate
  bool printPath = false, unpack = false, executable = false;                                        // nix-prefetch-url
  Str hashType = "sha256", name;
  bool wipe = false;                                                                                 // nix-collect-garbage
  Str olderThan, maxFreed;
  Str op, query, binding;                                                                            // nix-store
  bool useOutput = false, forceRealise = false, includeOutputs = false;
};
extern OldOpts O;

bool oldCommand(const Str &command);
// Takes the flag A of COMMAND, whose values come from VAL. False: it is one of those that all commands have; an error for others.
bool oldFlag(const Str &command, const Str &a, const std::function<Str(const Str &)> &val);
// ARGS: --arg and --argstr, names and expressions; LOCKFD is the garbage collector's lock, not yet held; WIPE deletes old generations of
// the profile
int runOld(const Str &command, const Strs &pos, const std::vector<std::pair<Str, Str>> &args, int lockFd,
           const std::function<void(const Str &)> &wipe);

void setSearchPath(const Strs &include);   // -I before $NIX_PATH, for the builtins that are not made yet
Str quotedNix(const Str &s);                // S as a Nix string
Str urlFolder(const Str &url);             // an expression for the unpacked tarball of a URL, channel:NAME or flake:REF

bool nixStoreFlag(const Str &a, const std::function<Str(const Str &)> &val);
int runNixStore(const Strs &pos, int lockFd);
