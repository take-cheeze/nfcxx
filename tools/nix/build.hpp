// Making store paths exist (docs/notes/nix.md, "Building"): from a binary cache when it has them, by a sandboxed build otherwise.
#pragma once
#include <atomic>
#include <chrono>

#include "remote.hpp"

struct Missing {
  StrSet build, copy, unknown;
  uint64_t download = 0, unpacked = 0;
};
extern bool repairWanted;   // --repair: what is wanted and there already is checked, and put right
struct BuildOpts {
  bool dryRun = false, rebuild = false;
  Str repair = {};   // this path is put in place again by a rebuild
  struct Missing *missing = nullptr;   // with dryRun: gets what is missing, which is not printed then
};
void realise(const StrSet &want, const BuildOpts &o = {});   // "drv!output" or plain store paths
// "nix copy --from": PATHS, and what they refer to if REFS, from one binary cache and by no build
void copyFromCache(const Str &url, const StrSet &paths, bool refs);
void fetchFromCache(const Str &url, const StrSet &paths);   // the same during an evaluation, for builtins.fetchClosure
// PATH with all that it refers to, under the names of their contents, straight from a cache: no signature is needed, as the caller has to
// compare the result with what is wanted
Str rewriteFromCache(const Str &url, const Str &path);
// who wants to see builds and downloads one by one (daemon.cpp), in place of their lines on standard error. From any thread
struct BuildWatch {
  enum Kind { copyPath = 100, transfer = 101, build = 105 };   // Nix's numbers
  virtual ~BuildWatch() = default;
  virtual uint64_t start(Kind k, const Str &text, const Strs &fields) = 0;
  virtual void line(uint64_t id, const Str &text) = 0;   // of a build's log
  virtual void phase(uint64_t, const Str &) {}           // that a build says it is in
  virtual bool shows() const { return false; }           // the lines, so that a failure does not have to repeat the last ones
  virtual void expect(Kind, uint64_t) {}                 // how many more of them are to come
  virtual void bytes(uint64_t, uint64_t, uint64_t) {}    // how many of a copy or transfer are done, and of how many
  virtual void stop(uint64_t id) = 0;
};
extern BuildWatch *watch;
void showProgress(const Str &format);   // log.cpp: raw, bar, internal-json; and the setting json-log-path
struct Watched {
  uint64_t id;
  Watched(BuildWatch::Kind k, const Str &text, const Strs &fields) : id(watch ? watch->start(k, text, fields) : 0) {}
  ~Watched() {
    if (watch) watch->stop(id);
  }
  Watched(const Watched &) = delete;
};
struct Copied {   // tells the watch now and then how much of a copy is done
  uint64_t id, of_, done = 0;
  std::chrono::steady_clock::time_point at{};
  void add(size_t n) {
    done += n;
    if (!watch) return;
    if (auto t = std::chrono::steady_clock::now(); done >= of_ || t - at > std::chrono::milliseconds(100)) at = t, watch->bytes(id, done, of_);
  }
  Source of(const Source &s) {
    return [this, s](char *p, size_t n) { s(p, n), add(n); };
  }
};
void tellPhase(uint64_t id, const Str &line);   // "@nix {...}", which nixpkgs' builders write at the start of a phase
void stopBuilds();                          // kills the builders; those that would follow fail
std::optional<Str> buildError(const Str &drv);   // why it failed in the last realise()
std::map<Str, std::pair<PathInfo, uint64_t>> offered(const StrSet &paths);   // those that a cache has, and the sizes of the downloads
// how the old commands end, one or more of these: 100 a builder failed, 101 it took too long, 102 a wrong hash, 104 another result than before
extern std::atomic<int> builderFailed;
void repairPath(const Str &p);   // a valid path with other contents than when it was registered: from a cache, or built again
Str buildLogFile(const Str &drv);
extern bool serving;   // for another machine: builds log their output as it is, and nothing else
BuildReply buildFor(const Str &drvPath, const Derivation &d);   // a build for another machine: all that it needs is here
void substitutePaths(const StrSet &paths);   // those that a cache has
StrSet inCache(StrSet paths);                // the same, only asked
// env.cpp: builders that make DEST, which is SHOWN in the store, and may use the directory TMP
void buildEnvBuiltin(const Derivation &d, const Str &dest, const Str &shown);
void unpackChannelBuiltin(const Derivation &d, const Str &dest, const Str &tmp);
// for "copy" from a cache to another place than this store
std::map<Str, PathInfo> cacheInfos(const Str &url, const StrSet &paths, bool refs);
void cacheArchive(const Str &path, const std::function<void(const Source &)> &use);
bool trustedRealisation(const Realisation &r);   // as far as conf asks for it
void keepLog(const Str &drv, const Str &text);               // as if it had been built here
Json inCacheAs(const Str &path);                             // how the cache of cacheInfos() has it: url, downloadSize, ...
Str buildLog(const Str &drv);                                // the kept log, or ""
void unzstd(const Str &from, const Str &to);                  // files
