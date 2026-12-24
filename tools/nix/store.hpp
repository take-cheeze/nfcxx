// The store: NAR serialization, store path computation, the database of valid paths and derivations (docs/notes/nix.md).
// The directory layout, the database schema and every hash are Nix's, so stock Nix can open the store
// (nix --store 'local?root=DIR').
#pragma once
#include <mutex>

#include "util.hpp"

using Sink = std::function<void(const char *, size_t)>;
using Source = std::function<void(char *, size_t)>;   // fills the buffer or throws
using PathFilter = std::function<bool(const Str &path, const char *type)>;

inline const Str storeDir = "/nix/store";

void narDump(const Str &path, const Sink &sink, const PathFilter &filter = nullptr);
void narRestore(const Source &src, const Str &dest);
Hash narHash(const Str &path, uint64_t *size = nullptr, const PathFilter &filter = nullptr);
void copyTree(const Str &from, const Str &to, const PathFilter &filter = nullptr);   // what a NAR keeps: exec bits and links
void canonicalise(const Str &path);   // read-only modes and mtime 1
void installPath(const Str &tmp, const Str &path);   // canonicalises TMP and moves it to PATH
void replacePath(const Str &tmp, const Str &path);   // the same where a valid path is: it is away for a moment only

bool isStorePath(const Str &p);        // exactly /nix/store/<hash>-<name>
Str toStorePath(const Str &p);         // the store path that P is in, or throws
bool inStore(const Str &p);
Str storeName(const Str &p);           // the part after the hash
void checkName(const Str &name);

Str makeStorePath(const Str &type, const Hash &sha256, const Str &name);
Str makeOutputPath(const Str &id, const Hash &h, const Str &name);
Str makeFixedPath(bool recursive, const Hash &h, const Str &name, const StrSet &refs = {}, bool self = false);
Str makeTextPath(const Str &name, const Hash &h, const StrSet &refs);

struct PathInfo {
  Str path, deriver, ca;
  Hash hash;
  uint64_t narSize = 0;
  StrSet refs;
  Strs sigs;
  bool ultimate = false;
  int64_t time = 0;   // of registration
  Str fingerprint() const;
  bool contentAddressed() const;   // the path is the one of its "ca"; one that refers to itself does not count
  size_t trustedSigs() const;      // by how many of the trusted keys it is signed; SIZE_MAX when it is content-addressed
};

void checkContents(const PathInfo &i, const Str &file);   // throws when FILE is not what I's content address names

struct DrvOutput {
  Str path, hashAlgo, hash;   // hashAlgo has the "r:" prefix for recursive fixed outputs
};
struct Derivation {
  Str name;
  std::map<Str, DrvOutput> outputs;
  std::map<Str, StrSet> inputDrvs;
  StrSet inputSrcs;
  Str system, builder;
  Strs args;
  StrMap env;
  bool fixed() const { return outputs.size() == 1 && !outputs.begin()->second.hash.empty(); }
  Str unparse(bool mask = false, const std::map<Str, StrSet> *inputs = nullptr) const;
  static Derivation parse(const Str &text, const Str &name);
  Str get(const Str &k, const Str &def = "") const { auto i = env.find(k); return i == env.end() ? def : i->second; }
};

struct Store {
  void *db = nullptr;
  std::recursive_mutex mu;
  void open();
  void reopen();
  bool valid(const Str &path);
  std::optional<PathInfo> query(const Str &path);
  void registerPaths(const std::vector<PathInfo> &infos);
  bool noDrvs = false;   // --read-only: derivations get their paths and are not written
  StrSet referrers(const Str &path);
  size_t addSigs(const Str &path, const Strs &sigs);   // how many are new
  void update(const PathInfo &i);                      // its contents: for a path that was repaired
  void remove(const StrSet &paths);   // unregisters and deletes
  StrSet allPaths();
  StrSet closure(const StrSet &paths);
  Str outputDeriver(const Str &path);
  // add contents; each returns the store path
  Str addText(const Str &name, const Str &text, const StrSet &refs);
  Str addPath(const Str &name, const Str &src, bool recursive = true, const Str &algo = "sha256", const PathFilter &filter = nullptr);
  Str addPathOnce(const Str &name, const Str &src, bool recursive, const Str &algo, const PathFilter &filter);
  Str addDerivation(const Derivation &d);
  const Derivation &readDrv(const Str &path);
  // hashes for output paths; an input-addressed derivation has one for all its outputs, under ""
  const StrMap &drvHashes(const Str &drvPath);
  void fillOutputs(Derivation &d);   // computes the output paths and their environment variables
  void addRoot(const Str &link, const Str &target);
  std::map<Str, Derivation> drvs;
  std::map<Str, StrMap> hashes;
};
extern Store store;
