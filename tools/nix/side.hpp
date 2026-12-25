// The two ends of a copy (copy.cpp), and what "--store URI" names when it is not a directory: another machine's store, a daemon's or a
// binary cache (elsewhere.cpp).
#pragma once
#include "store.hpp"

struct Side {
  Str name;
  virtual ~Side() = default;
  virtual std::map<Str, PathInfo> infos(const StrSet &top, bool closure, bool all) = 0;   // of those that are there
  virtual StrSet have(const StrSet &paths) = 0;
  virtual void get(const PathInfo &i, const std::function<void(const Source &)> &use) = 0;
  virtual void put(const PathInfo &i, const std::function<void(const Sink &)> &give) = 0;
  virtual void realisation(const Realisation &r);
  virtual void give(const PathInfo &i, const Sink &to);   // the archive in one go, for put()
  virtual std::optional<Str> log(const Str &) { throw no("build logs cannot be read"); }
  virtual void putLog(const Str &, const Str &) { throw no("build logs cannot be written"); }
  virtual void addSigs(const PathInfo &, const Strs &) { throw no("signatures cannot be added"); }
  virtual void build(const Strs &) { throw no("nothing can be built"); }   // paths, DRV!OUTPUT
  virtual void root(const Str &, const Str &) { throw no("no link can be made to what is"); }   // the link, the path
  virtual void profile(const Str &, const Str &) { throw no("no profile can be made of what is"); }   // which, the path
  virtual Json about() { return Json::object(); }                          // "store info": version, trusted
  Error no(const Str &what) const { return Error(what + " in the store '" + name + "'"); }
};
bool isCache(const Str &uri);
std::unique_ptr<Side> sideOf(const Str &uri, bool write);   // "": this store
StrSet allOfCache(const Str &uri);                          // the paths in a file:// cache
// copies what is not there yet of INFOS, which are FROM's, each after those that it refers to; WHERE: for the message
void copyBetween(Side &from, Side &to, std::map<Str, PathInfo> &infos, const Str &where);

// --- elsewhere.cpp ---
extern Str elsewhere;   // the URI of --store, or "" when it is a directory
void elsewhereCan(const Str &command, const Strs &pos);   // throws when COMMAND works only on a directory
std::optional<int> elsewhereCommand(const Str &command, const Strs &pos);   // when --store is elsewhere
void buildElsewhere(const Strs &want);
void rootElsewhere(const Str &link, const Str &path);
void profileElsewhere(const Str &at, const Str &path);
Strs toolIn(const Str &dir);   // the beginning of a command line: this tool on the store in DIR, with the settings of this process
std::optional<Str> logElsewhere(const Str &drv);   // from --store, or else from the caches
int copyLog(const Strs &pos);
int copySigs(const Strs &pos);
int cmdNar(const Strs &pos);
int cmdConfig(const Strs &pos);
int cmdRealisation(const Strs &pos);
int relay(const Str &socket);   // between a Unix socket and standard input and output
