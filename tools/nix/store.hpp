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
Hash gitHash(const Str &path, const Str &algo);   // the id of the blob or tree that Git would have for it; a folder may be empty here
Hash hashPathBy(const Str &method, const Str &algo, const Str &path);   // "nar", "flat", "text" or "git"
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
// the path and the "ca" of what has the hash H by METHOD ("nar", "flat", "text" or "git"); one that refers to itself has SELF
Str makeCaPath(const Str &method, const Hash &h, const Str &name, const StrSet &refs, bool self);
Str caText(const Str &method, const Hash &h);
Str outputName(const Str &drvName, const Str &out);   // of its store path
Str hashPart(const Str &path);
Str folded(const Hash &h);   // in 20 bytes

// Strings that stand for paths not known yet: of a derivation's own output, and of an output of REF, which is a derivation's path or,
// for one that is itself built, "DRV!OUTPUT"
Str placeholder(const Str &out);
Str upstreamPlaceholder(const Str &ref, const Str &out);

// replaces hash parts in what passes through
struct HashRewriter {
  StrMap map;
  Sink out;
  Str buf;
  void add(const char *p, size_t n);
  void finish();
  void flush(size_t keep);
};
// the hash of the file or folder F by METHOD, after REWRITE and with zero bytes in place of SELF (hash parts)
Hash hashModulo(const Str &method, const Str &algo, const Str &f, const Str &self, const StrMap &rewrite = {});
void rewriteTree(const Str &from, const Str &to, const StrMap &rewrite);   // a copy with other hash parts

struct PathInfo {
  Str path, deriver, ca;
  Hash hash;
  uint64_t narSize = 0;
  StrSet refs;
  Strs sigs;
  bool ultimate = false;
  int64_t time = 0;   // of registration
  Str fingerprint() const;
  bool contentAddressed() const;   // the path is the one of its "ca"
  size_t trustedSigs(bool byCa = true) const;   // by how many of the trusted keys it is signed; SIZE_MAX when BYCA and it is content-addressed
};

void checkContents(const PathInfo &i, const Str &file);   // throws when FILE is not what I's content address names

struct DrvOutput {
  // hashAlgo: with "r:" for a NAR, "text:" for a text and "git:" for Git's hash; the hash: "" when only the build shows it, "impure" when each build may differ
  Str path, hashAlgo, hash;
  Str method() const { return hashAlgo.compare(0, 2, "r:") == 0 ? "nar" : hashAlgo.compare(0, 5, "text:") == 0 ? "text"
      : hashAlgo.compare(0, 4, "git:") == 0 ? "git" : "flat"; }
  Str algo() const { return hashAlgo.substr(hashAlgo.rfind(':') + 1); }
};
struct Realisation {   // what an output of a derivation was: ID is a hash of the derivation, not of its file
  Str id, out, path;
  Strs sigs;
  Json json() const;
  static Realisation parse(const Json &j);
  Str fingerprint() const;
  bool trusted() const;   // signed by one of the trusted keys
};
struct Derivation {
  Str name;
  std::map<Str, DrvOutput> outputs;
  std::map<Str, StrSet> inputDrvs;   // outputs of a derivation, or of one that is itself built: "DRV!OUTPUT"
  StrSet inputSrcs;
  Str system, builder;
  Strs args;
  StrMap env;
  bool fixed() const { return outputs.size() == 1 && !outputs.begin()->second.hash.empty() && !impure(); }
  bool impure() const { return !outputs.empty() && outputs.begin()->second.hash == "impure"; }
  bool floating() const { return !outputs.empty() && !outputs.begin()->second.hashAlgo.empty() && !fixed(); }   // its paths are those of its contents
  bool deferred() const { return !outputs.empty() && outputs.begin()->second.hashAlgo.empty() && outputs.begin()->second.path.empty(); }
  bool dynamic() const;       // it needs outputs of derivations that are built first
  bool needsResolve() const;  // it is built as another one, that names the paths of its inputs
  Str unparse(bool mask = false, const std::map<Str, StrSet> *inputs = nullptr) const;
  static Derivation parse(const Str &text, const Str &name);
  Str get(const Str &k, const Str &def = "") const { auto i = env.find(k); return i == env.end() ? def : i->second; }
};

// the parts below ABOVE, or the derivations when that is "", of a tree with keys such as "DRV!OUTPUT", and whether these have parts
std::vector<std::pair<Str, bool>> inputNodes(const std::map<Str, StrSet> &in, const Str &above);

struct Store {
  void *db = nullptr;
  std::recursive_mutex mu;
  void open();
  void reopen();
  bool valid(const Str &path);
  std::optional<PathInfo> query(const Str &path);
  void registerPaths(const std::vector<PathInfo> &infos, bool again = false);   // AGAIN: also what is valid already gets the new information
  void registerAll(const std::vector<PathInfo> &infos, bool again);   // without auto-optimise-store
  bool noDrvs = false;   // --read-only: derivations get their paths and are not written
  StrSet referrers(const Str &path);
  size_t addSigs(const Str &path, const Strs &sigs);   // how many are new
  void update(const PathInfo &i);                      // its contents: for a path that was repaired
  void remove(const StrSet &paths);   // unregisters and deletes
  StrSet allPaths();
  StrSet closure(const StrSet &paths);
  Str outputDeriver(const Str &path);
  StrSet derivers(const Str &path);         // all that are valid
  Str byHashPart(const Str &h);             // "" when there is none
  void checkOutputs(const Derivation &d);   // throws when they are not the paths that D has to have
  // add contents; each returns the store path
  Str addText(const Str &name, const Str &text, const StrSet &refs);
  Str addPath(const Str &name, const Str &src, bool recursive = true, const Str &algo = "sha256", const PathFilter &filter = nullptr);
  Str addPathBy(const Str &method, const Str &name, const Str &src, const Str &algo, const PathFilter &filter = nullptr);
  Str addPathOnce(const Str &method, const Str &name, const Str &src, const Str &algo, const PathFilter &filter);
  Str addDerivation(const Derivation &d);
  const Derivation &readDrv(const Str &path);
  // hashes for output paths; an input-addressed derivation has one for all its outputs, under "". Deferred: its paths are not known
  // before some of what it needs is built
  struct DrvHashes {
    StrMap by;
    bool deferred = false;
  };
  const DrvHashes &drvHashes(const Str &drvPath);
  void fillOutputs(Derivation &d);   // computes the output paths, if that is possible, and their environment variables
  // content-addressed outputs
  bool realisations = false;   // the database has a table for them
  Str realisationId(const Str &drvPath, const Str &out);
  std::optional<Realisation> realisation(const Str &id, const Str &out);
  void addRealisation(const Realisation &r);   // its path is valid; an older one stays
  std::optional<Str> outputPath(const Str &ref, const Str &out);   // when it is known; REF as in inputDrvs
  Str builtPath(const Str &ref, const Str &out);                   // throws when it is not
  Str resolveDrv(const Str &drvPath);   // the derivation with its inputs' paths in place of their derivations; all are built
  StrMap impureOutputs;                 // "DRV!OUTPUT": what this process has built
  void noteImpure(const Str &drv, const Str &out, const Str &path) {
    std::lock_guard<std::recursive_mutex> g(mu);
    impureOutputs[drv + "!" + out] = path;
  }
  void addRoot(const Str &link, const Str &target);
  std::map<Str, Derivation> drvs;
  std::map<Str, DrvHashes> hashes;
  StrMap ids;
};
extern Store store;
