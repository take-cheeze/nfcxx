// The commands about store paths (docs/notes/nix.md, "The store's commands"): store, copy, path-info, why-depends, key and search.
// They have their options here; main.cpp has what installables need.
#pragma once
#include "eval.hpp"

struct StoreOpts {
  bool json = false, dryRun = false, recursive = false, noRecursive = false, all = false, derivation = false, fromStdin = false;
  bool size = false, closureSize = false, sigs = false, human = false;                        // path-info
  bool noContents = false, noTrust = false, ignoreLiveness = false, longList = false, directory = false, precise = false;
  bool executable = false, unpack = false, noCheckSigs = false, substituteThere = false;
  int sigsNeeded = 0;
  std::optional<uint64_t> max;
  Str show;   // gc: "roots", "live" or "dead" are shown and nothing is deleted
  Str name, mode, hashType, expectedHash, keyFile, keyName, from, to, outLink, profile;
  Strs exclude, substituters;   // of search; of copy-sigs
};
extern StoreOpts S;

// whether A is an option of COMMAND that is known here; VAL gives its argument. POS: the arguments so far
bool storeFlag(const Str &command, Strs &pos, const Str &a, const std::function<Str()> &val);
Str storeDirArg(const Str &uri);   // the directory of a --store
// runs COMMAND if it is one of these; LOCKFD is the garbage collector's lock, not yet held
std::optional<int> storeCommand(const Str &command, const Strs &pos, int lockFd);

// from main.cpp: the store paths of installables, built first if BUILD, or their derivations; without ARGS the default one if DEF
extern std::function<StrSet(const Strs &args, bool build, bool drv, bool def)> installablePaths;
extern std::vector<Realisation> topRealisations;   // of the outputs that it gave last
// the sets and packages that "search" starts from, with their attribute paths
extern std::function<std::vector<std::pair<Strs, Value *>>(const Str &installable)> searchRoots;

// search.cpp, copy.cpp
int cmdSearch(const Strs &pos);
int cmdCopy(const Strs &pos);
// copies of these, which are a closure, under the names of their contents: old path -> new. TREE gives the files of one, perhaps in its directory
StrMap makeContentAddressed(const std::map<Str, PathInfo> &infos, const std::function<Str(const PathInfo &, const TmpDir &)> &tree);
void serveArgs(Strs &in);   // "nix-store --serve [--write]" as a subcommand of "store"
// the garbage collector for a client of the daemon, and its roots: what each is, and its path
enum class Collect { live, dead, deleteDead, these };   // Nix's numbers
struct Collected {
  StrSet paths;
  uint64_t freed = 0;
};
Collected collectFor(Collect what, const StrSet &paths, std::optional<uint64_t> max, int lockFd);
std::map<Str, Str> collectorRoots(int lockFd);
void optimisePaths(const Strs &paths);   // the setting auto-optimise-store
std::map<Str, Strs> signaturesFrom(const Str &uri, const StrSet &paths);   // those that the store at URI has
extern bool askRootsDaemon;   // the store parameter use-roots-daemon
StrSet runningRoots();        // what running programs use
Strs rootsOfDaemon();         // daemon.cpp: what a "store roots-daemon" says of them
int rootsDaemon();
void makeRoom(int lockFd);          // the settings min-free and max-free
extern pid_t collectorClient;   // its arguments do not count as a use of what they name, nor those of the processes above it
std::pair<uint64_t, size_t> optimiseStore();   // the bytes freed, and the files that were linked
int copyPeer();   // the other local store's side of a copy

std::map<Str, StrSet> gcRoots();   // valid paths, and the links and processes that keep them
StrSet selectedPaths(const Strs &pos, bool build);   // with --all, --recursive and --derivation
// "path-info" of PS; OTHER: what is known of these and their closures, when it is not this store that has them
int showPathInfo(const StrSet &ps, const std::map<Str, PathInfo> *other = nullptr);
std::pair<Str, Hash> prefetchFile(const Str &url);   // "store prefetch-file": the store path and the hash
Strs inOrder(const StrSet &paths);                   // each after those that it refers to
Str showSize(int64_t bytes);                         // "1.5 MiB"
struct UriParts {
  Str base;
  StrMap params;
};
UriParts parseStoreUri(const Str &uri);   // params: decoded
