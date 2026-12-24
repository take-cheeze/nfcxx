// "nix-store --serve [--write]": this store for another machine's Nix (stock, or this one), which starts it by ssh for ssh:// stores and
// remote builders. Requests come on standard input and answers go to standard output, in Nix's "serve" protocol; messages and the output
// of builds go to standard error. Whoever may start this with --write may change the store: as in Nix, signatures are then not asked for.
#include <fcntl.h>
#include <unistd.h>

#include <algorithm>

#include "build.hpp"
#include "storecmd.hpp"

void serveArgs(Strs &in) {
  if (in.empty() || in[0] != "nix-store") return;
  Strs r{"store", "__serve"};
  bool serve = false, write = false;
  for (size_t i = 1; i < in.size(); i++) {
    if (in[i] == "--serve") serve = true;
    else if (in[i] == "--write") write = true;
    else r.push_back(in[i]);
  }
  if (!serve) return;
  if (write) r.insert(r.begin() + 2, "write");
  in = r;
}

int serveStore(bool write) {
  serving = true;
  Wire w;
  bool ended = false;
  w.in = 0, w.out = fcntl(1, F_DUPFD_CLOEXEC, 10);
  if (w.out < 0 || dup2(2, 1) < 0) sysErr("serving the store");   // nothing else gets between the answers
  w.ended = [&] { return ended = true, Str("the client ended the connection"); };
  auto mayWrite = [&](const char *what) {
    if (!write) throw Error(Str(what) + " is not allowed: 'nix-store --serve' was started without '--write'");
  };
  // limits that a client can ask for: silence, time, the log's size; what follows in newer versions
  uint64_t minor = 0;
  auto options = [&] {
    uint64_t silence = w.num(), time = w.num(), log = w.num(), repeats = minor >= 3 ? w.num() : 0;
    if (minor >= 3) w.num();
    conf.keepFailed = minor >= 7 && w.num();
    if (silence || time || log || repeats)
      warnMsg("limits of a build's time, silence and log, and repeated builds, are not supported by the machine's nfcxx nix");
  };
  if (w.num() != serveMagic1) throw Error("this is not a client of 'nix-store --serve'");
  w.put(serveMagic2).put(serveVersion).flush();
  uint64_t v = w.num();
  if (v >> 8 != 2 || (v & 255) < 5) throw Error("the client's version of the protocol is not supported");
  minor = std::min(v, serveVersion) & 255;
  for (;;) {
    uint64_t op;
    try {
      op = w.num();
    } catch (Error &) {
      if (ended) return 0;
      throw;
    }
    if (op == 1) {   // which of these are valid
      w.num();       // to keep them from the garbage collector: it does not run beside this process
      bool substitute = w.num();
      StrSet ps = w.paths(), have;
      if (substitute && write) substitutePaths(ps);
      for (auto &p : ps)
        if (store.valid(p)) have.insert(p);
      w.putAll(have);
    } else if (op == 2) {
      for (auto &p : w.paths())
        if (auto i = store.query(p)) {
          w.put(p).put(i->deriver).putAll(i->refs).put(i->narSize).put(i->narSize).put("sha256:" + i->hash.base32()).put(i->ca).putAll(i->sigs);
        }
      w.put(Str());
    } else if (op == 3) {
      Str p = w.path();
      if (!store.valid(p)) throw Error("path '" + p + "' is not valid");
      narDump(p, [&](const char *q, size_t n) { w.raw(q, n); });
    } else if (op == 6) {   // build paths, or outputs of derivations: PATH.drv!OUTPUTS
      Strs l = w.strs();
      options();
      mayWrite("building paths");
      try {
        StrSet want;
        for (auto &x : l) {
          size_t e = x.find('!');
          Str p = x.substr(0, e);
          if (p.find('\0') != Str::npos || !isStorePath(p)) throw Error("'" + p + "' is not a store path");
          if (e == Str::npos) want.insert(p);
          else if (!store.valid(p)) throw Error("path '" + p + "' is not valid");
          else if (x.substr(e + 1) != "*")
            for (auto &o : splitStr(x.substr(e + 1), ',')) want.insert(p + "!" + o);
          else
            for (auto &[o, y] : store.readDrv(p).outputs) want.insert(p + "!" + o);
        }
        realise(want);
        w.put((uint64_t)0);
      } catch (Error &e) {
        w.put((uint64_t)1).put(Str(e.what()));
      }
    } else if (op == 7) {
      bool outputs = w.num();
      StrSet ps = w.paths();
      if (outputs) throw Error("closures with the outputs of derivations are not supported");
      for (auto &p : ps)
        if (!store.valid(p)) throw Error("path '" + p + "' is not valid");
      w.putAll(store.closure(ps));
    } else if (op == 8) {
      Str drv = w.path();
      if (!endsWith(drv, ".drv")) throw Error("'" + drv + "' is not a derivation");
      Str n = storeName(drv);
      Derivation d = readDerivation(w, n.substr(0, n.size() - 4));
      options();
      mayWrite("building a derivation");
      conf.builders = "";   // it is this machine that was asked
      BuildReply b = buildFor(drv, d);
      w.put(b.status).put(b.error);
      if (minor >= 3) w.put((uint64_t)(b.status == 0)).put((uint64_t)0).put((uint64_t)0).put((uint64_t)0);
      if (minor >= 6) w.put((uint64_t)0);   // only content-addressed derivations need to say what their outputs are
    } else if (op == 9) {
      mayWrite("adding paths");
      PathInfo i;
      i.path = w.path(), i.deriver = w.path(true), i.hash = parseHash(w.str(256), "sha256"), i.refs = w.paths(), i.time = (int64_t)w.num();
      i.narSize = w.num(), w.num(), i.sigs = w.strs(), i.ca = w.str(4096);
      mayAdd(i, false);
      uint64_t left = i.narSize;
      receivePath(i, [&](char *p, size_t n) {
        if (n > left) throw Error("the archive of '" + i.path + "' is larger than announced");
        w.read(p, n), left -= n;
      });
      w.put((uint64_t)1);
    } else throw Error("unknown request " + std::to_string(op) + " to 'nix-store --serve'");
    w.flush();
  }
}
