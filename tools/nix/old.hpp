// The commands from before "nix": nix-build, nix-instantiate, nix-prefetch-url, nix-collect-garbage, nix-hash, nix-copy-closure (old.cpp),
// nix-store (nixstore.cpp, nixops.cpp), nix-env and nix-channel (env.cpp), as far as they are thin fronts of what the others do
// (docs/notes/nix.md, "The old commands").
#pragma once
#include "eval.hpp"

struct OldOpts {
  Strs attrs, include;
  bool exprs = false, check = false, repair = false, dryRun = false, noLink = false;
  Str link = "result", root;                                                                         // -o, --add-root
  bool eval = false, strict = false, json = false, raw = false, readWrite = false, findFile = false;   // nix-instantiate
  bool parse = false, xml = false, noLocation = false;
  bool printPath = false, unpack = false, executable = false;                                        // nix-prefetch-url
  bool typed = false;
  Str hashType = "sha256", name;
  std::optional<bool> pure;
  bool wipe = false;                                                                                 // nix-collect-garbage
  Str olderThan, maxFreed;
  Str op, binding;                                                                                   // nix-store
  Strs flags;                                                                                        // of the operation
  bool noOutput = false, fromStdin = false;
  bool flat = false, truncate = false;                                                               // nix-hash
  Str format = "base16", convert;
  bool from = false, includeOutputs = false, substitute = false, compress = false;                   // nix-copy-closure
};
extern OldOpts O;

bool oldCommand(const Str &command);
// Takes the flag A of COMMAND, whose values come from VAL. False: it is one of those that all commands have; an error for others.
bool oldFlag(const Str &command, const Str &a, const std::function<Str(const Str &)> &val);
// ARGS: --arg and --argstr, names and expressions; LOCKFD is the garbage collector's lock, not yet held
int runOld(const Str &command, const Strs &pos, const std::vector<std::pair<Str, Str>> &args, int lockFd);

void setSearchPath(const Strs &include);   // -I before $NIX_PATH, for the builtins that are not made yet
Str quotedNix(const Str &s);                // S as a Nix string
Str urlFolder(const Str &url);             // an expression for the unpacked tarball of a URL, channel:NAME or flake:REF

bool nixStoreFlag(const Str &a, const std::function<Str(const Str &)> &val);
int runNixStore(Strs pos, int lockFd);
Str storePathOf(const Str &arg);              // of a path in the store, or of a link to one
StrSet withOutputs(const StrSet &closure);    // also the valid outputs of its derivations, with all that they need

// nixops.cpp
PathInfo validInfo(const Str &path);
void showTree(const Str &path);
void showGraph(StrSet paths, bool graphml);
void exportPaths(const StrSet &paths);   // to standard output
Strs importPaths(int fd);
void dumpDb(const Strs &paths);
// paths that are in the store's folder already, from a text of --dump-db or, without HASHES, --register-validity. AGAIN: also valid ones;
// CANONICAL: their modes and times are set
void registerFrom(const Str &text, bool hashes, bool again, bool canonical);
bool verifyPath(const Str &path);
int verifyStore(bool contents, bool repair);

Str showExpr(Expr *e);   // show.cpp

struct AutoArgs {
  std::vector<std::pair<Str, Str>> texts;   // --arg and --argstr
  Attrs *args = nullptr;
  Value *call(Value *v);                      // V, called with them when it is a function that takes a set
  Value *select(Value *v, const Str &path);   // the attribute path PATH below V
};
bool isUrl(const Str &p);
void evalSource(const Str &p, Value &v);   // -f: a file, <NAME>, a URL's tarball or "-"

void envArgs(const Strs &in);   // before the flags of nix-env are read: some mean another thing for a query
bool envFlag(const Str &command, const Str &a, const std::function<Str(const Str &)> &val);
int runNixEnv(const Strs &pos, const std::vector<std::pair<Str, Str>> &args);
Json nixEnvPackages(const Str &path);   // [{name, path}] of a profile that nix-env made, at PATH in the store
int runNixChannel(const Strs &pos);
