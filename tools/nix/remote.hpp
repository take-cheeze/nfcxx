// Stores on other machines and binary caches on the web (docs/notes/nix.md, "Other machines"): ssh:// and ssh-ng:// (remote.cpp), what
// "nix-store --serve" answers (serve.cpp), remote builders (builders.cpp), and curl's arguments for http(s):// and s3:// (webcache.cpp).
#pragma once

#include "store.hpp"

struct UriParts;

// --- the protocols' numbers and strings, over two pipes ---
struct Wire {
  int in = -1, out = -1;
  Str rbuf, wbuf;
  size_t at = 0;
  uint64_t taken = 0;           // by strings since the last question, which is bounded
  std::function<size_t(char *, size_t)> from = {};   // read from this and not from IN; 0 at its end
  const char *kind = "answer";                              // what comes from there, for messages
  std::function<Str()> ended;   // says why there is no more to read
  void read(char *p, size_t n);
  uint64_t num();
  Str str(size_t max = 1 << 26);
  Strs strs();
  Str path(bool mayBeEmpty = false);
  StrSet paths();
  Wire &put(uint64_t v);
  Wire &put(const Str &s);
  template <class T> Wire &putAll(const T &l) {
    put((uint64_t)l.size());
    for (auto &x : l) put(Str(x));
    return *this;
  }
  void raw(const char *p, size_t n);
  void flush();
};
// a derivation without its input derivations, as both protocols have it
void putDerivation(Wire &w, const Derivation &d);
Derivation readDerivation(Wire &w, const Str &name);
const uint64_t serveMagic1 = 0x390c9deb, serveMagic2 = 0x5452eecb, serveVersion = 0x207;

struct BuildReply {
  uint64_t status = 0;   // 0 built, 1 substituted, 2 valid already, 13 the same by another derivation; others are failures
  Str error;
  std::map<Str, Realisation> outputs = {};
  bool ok() const { return status <= 2 || status == 13; }
};
void putOutputs(Wire &w, const BuildReply &b);
struct RemoteStore {
  Str name;   // for messages: no parameters
  bool noSigs = false;   // put() asks it to take paths without a signature, also when require-sigs is on
  virtual ~RemoteStore() = default;
  virtual StrSet have(const StrSet &paths, bool substitute) = 0;
  virtual std::map<Str, PathInfo> infos(const StrSet &paths, bool closure) = 0;   // of those that are there
  virtual StrSet all() { throw Error("'--all' is not possible with '" + name + "': the protocol of ssh:// has no such question (ssh-ng:// has)"); }
  virtual void get(const PathInfo &i, const std::function<void(const Source &)> &use) = 0;
  virtual void put(const PathInfo &i, const std::function<void(const Sink &)> &give) = 0;
  virtual BuildReply build(const Str &drv, const Derivation &d) = 0;
  virtual void buildAll(const Strs &want) = 0;   // paths, and DRV!OUTPUT of derivations that are there; throws when one fails
  virtual void putLog(const Str &, const Str &) { throw Error("build logs cannot be copied to '" + name + "' (ssh-ng:// can)"); }
  virtual void addSigs(const Str &, const Strs &) { throw Error("signatures cannot be added in '" + name + "' (ssh-ng:// can)"); }
  virtual Json about() { return Json::object(); }
  virtual std::optional<Realisation> realisation(const Str &, const Str &) { return {}; }   // ssh:// has no such questions
  virtual bool addRealisation(const Realisation &) { return false; }
};
bool isRemoteUri(const Str &uri);   // also "daemon" and unix://SOCKET, for a daemon of this host
// LOG gets the lines that the other side writes to its standard error; without it they go to ours
std::unique_ptr<RemoteStore> connectRemote(const Str &uri, const std::function<void(const Str &)> &log = nullptr);

// copy.cpp: the other end of a transfer into this store
void mayAdd(const PathInfo &i, bool sigs = true);
// reads all of the archive, also when the path is there; LOCKED: by the caller
// CHECK: what a derivation says about its outputs too
void receivePath(const PathInfo &i, const Source &src, bool locked = false, bool check = false);

// --- builders.cpp ---
struct BuildNeeds {
  Str system;
  Strs features;
  bool builtin = false, preferLocal = false;
  bool local() const;   // this machine can do it
};
struct BuildPlace {
  int machine = -1;   // -1: here
  std::shared_ptr<void> slot = {};   // held for the time of the build
};
size_t builderSlots();   // how many builds all machines take
// where DRV is to be built when RUNNING builds are under way here; nothing when it has to wait; throws when it is impossible
std::optional<BuildPlace> placeFor(const Str &drv, const BuildNeeds &n, size_t running);
bool buildRemotely(const Str &drv, const BuildPlace &p);   // false: the machine cannot be reached, and is not asked again

// --- webcache.cpp ---
struct WebCache {
  Str name;     // for messages: no parameters, no password
  Str base;     // the URL that a file's name is added to
  Strs args;    // for curl
  Str config;   // for curl's standard input: may have secrets
  bool s3 = false;
};
// URI: file://, http(s):// or s3://. Parameters that it does not know are put in REST, or are an error without one
WebCache webCache(const Str &uri, StrMap *rest = nullptr);
Str curlLine(const Str &option, const Str &value);   // a line of curl's configuration
void s3Check(const WebCache &c);   // throws when the bucket is not a binary cache that can be read
StrSet webHas(const WebCache &c, const Strs &names);
std::optional<Str> webGet(const WebCache &c, const Str &name);   // a small file; nothing when it is not there
void webPut(const WebCache &c, const Str &name, const Str &file, const Str &type);

// --- serve.cpp ---
int serveStore(bool write);

// --- daemon.cpp ---
void daemonArgs(Strs &in);   // "nix-daemon" as "daemon"
bool daemonFlag(const Str &a);
int runDaemon(const Strs &pos);
