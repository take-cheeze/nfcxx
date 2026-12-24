// Making store paths exist (docs/notes/nix.md, "Building"): from a binary cache when it has them, by a sandboxed build otherwise.
#pragma once
#include <atomic>

#include "remote.hpp"

struct BuildOpts {
  bool dryRun = false, rebuild = false;
  Str repair = {};   // this path is put in place again by a rebuild
};
void realise(const StrSet &want, const BuildOpts &o = {});   // "drv!output" or plain store paths
// "nix copy --from": PATHS, and what they refer to if REFS, from one binary cache and by no build
void copyFromCache(const Str &url, const StrSet &paths, bool refs);
void fetchFromCache(const Str &url, const StrSet &paths);   // the same during an evaluation, for builtins.fetchClosure
// PATH with all that it refers to, under the names of their contents, straight from a cache: no signature is needed, as the caller has to
// compare the result with what is wanted
Str rewriteFromCache(const Str &url, const Str &path);
extern std::atomic<bool> builderFailed;   // some builder ended with an error
void repairPath(const Str &p);   // a valid path with other contents than when it was registered: from a cache, or built again
Str buildLogFile(const Str &drv);
extern bool serving;   // for another machine: builds log their output as it is, and nothing else
BuildReply buildFor(const Str &drvPath, const Derivation &d);   // a build for another machine: all that it needs is here
void substitutePaths(const StrSet &paths);   // those that a cache has
// for "copy" from a cache to another place than this store
std::map<Str, PathInfo> cacheInfos(const Str &url, const StrSet &paths, bool refs);
void cacheArchive(const Str &path, const std::function<void(const Source &)> &use);
bool trustedRealisation(const Realisation &r);   // as far as conf asks for it
void keepLog(const Str &drv, const Str &text);               // as if it had been built here
Json inCacheAs(const Str &path);                             // how the cache of cacheInfos() has it: url, downloadSize, ...
Str buildLog(const Str &drv);                                // the kept log, or ""
void unzstd(const Str &from, const Str &to);                  // files
