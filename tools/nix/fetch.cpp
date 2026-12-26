#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <ctime>

#include "build.hpp"
#include "flake.hpp"
#include "helper.hpp"

// DIRS: count the directories' own times too, as Nix does for path inputs. LISTED: P was in its directory a moment ago; when it is gone by
// now it does not count (another process that writes the lock file renames a file in the folder).
static int64_t newest(const Str &p, bool dirs, bool listed = false) {
  struct stat st;
  if (lstat(p.c_str(), &st) < 0) {
    if (listed && errno == ENOENT) return 0;
    sysErr("getting status of '" + p + "'");
  }
  int64_t t = S_ISDIR(st.st_mode) && !dirs ? 0 : st.st_mtime;
  if (S_ISDIR(st.st_mode))
    for (auto &n : listDir(p)) t = std::max(t, newest(p + "/" + n, dirs, true));
  return t;
}
Str unpackArchive(const Str &file, const Str &dir, int64_t *lastModified) {
  mkdirs(dir);
  Str head;
  {
    FILE *f = fopen(file.c_str(), "rb");
    char b[4];
    if (f) head.assign(b, fread(b, 1, 4, f)), fclose(f);
  }
  Str src = file;
  TmpDir t;
  if (head == "\x28\xb5\x2f\xfd") unzstd(file, src = t.path + "/tar");   // tar would need the zstd program
  if (head == "PK\3\4") hostRun({"unzip", "-q", hostPath(file), "-d", hostPath(dir)});
  else hostRun({"tar", "--extract", "--no-same-owner", "--no-same-permissions", "--file", hostPath(src), "--directory", hostPath(dir)});
  auto l = listDir(dir);
  Str top = l.size() == 1 && isDir(dir + "/" + l[0]) ? dir + "/" + l[0] : dir;
  if (lastModified) *lastModified = newest(top, false);
  return top;
}
// git archive writes the commit into a global pax header; GitHub, GitLab and SourceHut serve git archive's output, so one download
// answers both what a branch points to and what it holds, without their rate-limited APIs
static Str archiveCommit(const Str &file) {
  HostPipe g({"gzip", "-dc", hostPath(file)});
  Str h;
  char b[2048];
  while (h.size() < sizeof b) {
    ssize_t n = read(g.fd, b, sizeof b - h.size());
    if (n <= 0) break;
    h.append(b, (size_t)n);
  }
  size_t p = h.find(" comment=", 512);
  if (h.size() < 1024 || h[156] != 'g' || p == Str::npos || p > 600) return "";
  return h.substr(p + 9, 40);
}

// --- references, in scripts/nfcxx-nix-ref.rb and nfcxx-nix-fetch.rb ---
Input parseRef(const Str &ref, const Str &base, bool search) {
  Json q = Json::object();
  q["ref"] = ref, q["base"] = base, q["search"] = Json(search);
  return helperCall("parseRef", q);
}
Json inputCall(const char *what, const Input &in) {
  Json q = Json::object();
  q["input"] = in;
  return helperCall(what, q);
}
Str showRef(const Input &in) { return inputCall("showRef", in).s; }
Input resolveRef(const Input &in) { return in.strOr("type", "") == "indirect" ? inputCall("resolveRef", in) : in; }

// --- a cache of what mutable references pointed to, for an hour as in Nix (tarball-ttl) ---
static Str cacheFile(const Str &key) { return "/nix/var/nix/nfcxx-cache/" + hashString("sha256", key).hex().substr(0, 40) + ".json"; }
static std::optional<Json> cached(const Str &key, bool forever) {
  if (conf.refresh && !forever) return {};
  Str f = cacheFile(key);
  struct stat st;
  if (stat(f.c_str(), &st) < 0 || (!forever && !conf.offline && st.st_mtime + conf.tarballTtl < time(nullptr))) return {};
  try {
    return Json::parse(readFile(f));
  } catch (Error &) {
    return {};
  }
}
static void remember(const Str &key, const Json &j) {
  Str f = cacheFile(key), t = f + "." + std::to_string(getpid());
  mkdirs(dirName(f));
  writeFile(t, j.dump());
  rename(t.c_str(), f.c_str());
}

// --- fetching, in scripts/nfcxx-nix-fetch.rb ---
static Str treeHash(const Str &sp) { return store.query(sp)->hash.sri(); }
Fetched fetchedFrom(const Json &j) { return {j.str("path"), *j.get("locked"), *j.get("info")}; }

static std::optional<Str> sourceWithHash(const Str &narHash) {
  Str p = makeFixedPath(true, parseHash(narHash, ""), "source");
  if (store.valid(p)) return p;
  return {};
}
void fetchEarly(const std::vector<Input> &in) {
  Json q = Json::object();
  q["inputs"] = Json::array();
  for (auto &i : in)
    if (Str h = i.strOr("narHash", ""); h.empty() || !sourceWithHash(h)) q["inputs"].push(i);
  if (q.get("inputs")->a.size() > 1) helperCall("early", q);
}
// VERIFY: a commit that has to be signed is looked at even when its tree is here
static bool wantsSignature(const Input &i) { return i.get("publicKey") || i.get("publicKeys") || i.get("verifyCommit"); }
Fetched fetchInput(const Input &in, bool verify) {
  if (verify && wantsSignature(in)) {
    Json q = Json::object();
    q["input"] = in, q["verify"] = Json(true);
    return fetchedFrom(helperCall("fetch", q));
  }
  // the usual case, an input that is locked and here, needs no helper
  if (Str h = in.strOr("narHash", ""), t = in.strOr("type", "indirect"); !h.empty() && t != "indirect")
    if (auto p = sourceWithHash(h)) return {*p, in, Json::object()};
  return fetchedFrom(inputCall("fetch", in));
}

// what the helper asks for
void registerFetchOps() {
  static std::map<Str, std::unique_ptr<TmpDir>> tmps;
  auto &o = helperOps;
  registerDownloadOps();
  o["registry"] = [](const Json &) {
    Json r = Json::object();
    r["url"] = conf.flakeRegistry, r["use"] = Json(conf.useRegistries);
    return r;
  };
  o["warnDirty"] = [](const Json &) { return Json(conf.warnDirty); };
  o["allowDirty"] = [](const Json &) { return Json(conf.on("allow-dirty")); };
  o["allowDirtyLocks"] = [](const Json &) { return Json(conf.on("allow-dirty-locks")); };
  o["sourceWithHash"] = [](const Json &q) {
    auto p = sourceWithHash(q.str("narHash"));
    return p ? Json(*p) : Json();
  };
  o["valid"] = [](const Json &q) { return Json(store.valid(q.str("path"))); };
  o["narHash"] = [](const Json &q) { return Json(treeHash(q.str("path"))); };
  o["addSource"] = [](const Json &q) { return Json(store.addPath("source", q.str("path"))); };
  o["sha256"] = [](const Json &q) { return Json((q.get("file") ? hashFile("sha256", q.str("file")) : hashString("sha256", q.str("text"))).hex()); };
  o["cached"] = [](const Json &q) { return cached(q.str("key"), q.get("forever")->b).value_or(Json()); };
  o["remember"] = [](const Json &q) { return remember(q.str("key"), *q.get("value")), Json(); };
  o["newest"] = [](const Json &q) { return Json(newest(q.str("path"), true)); };
  o["makeTmp"] = [](const Json &) {
    auto t = std::make_unique<TmpDir>();
    Str p = t->path;
    tmps[p] = std::move(t);
    return Json(p);
  };
  o["removeTmp"] = [](const Json &q) { return tmps.erase(q.str("path")), Json(); };
  o["archiveCommit"] = [](const Json &q) { return Json(archiveCommit(q.str("file"))); };
  o["unpack"] = [](const Json &q) {
    int64_t lm = 0;
    Json r = Json::object();
    r["top"] = unpackArchive(q.str("file"), q.str("dir"), &lm), r["lastModified"] = Json(lm);
    return r;
  };
  o["copyFiles"] = [](const Json &q) {   // the files of a tree that a list with NULs names
    const Str &from = q.str("from"), &to = q.str("to");
    mkdirs(to);
    for (auto &n : splitStr(readFile(q.str("list")), '\0')) {
      struct stat st;
      if (n.empty() || lstat((from + "/" + n).c_str(), &st) < 0 || S_ISDIR(st.st_mode)) continue;   // deleted, or a submodule
      mkdirs(dirName(to + "/" + n));
      if (!exists(to + "/" + n)) copyTree(from + "/" + n, to + "/" + n);
    }
    return Json();
  };
  o["copyTree"] = [](const Json &q) {   // to a new folder or an empty one
    rmdir(q.str("to").c_str());
    return copyTree(q.str("from"), q.str("to")), Json();
  };
  o["run"] = [](const Json &q) {   // outside of the namespace
    Strs argv;
    for (auto &a : q.get("argv")->a) argv.push_back(a.s);
    RunOpts opt;
    opt.cwd = q.str("cwd"), opt.stdoutFile = q.str("file"), opt.input = q.str("input");
    if (const Str &f = q.str("inputFile"); !f.empty()) opt.input = readFile(f);
    for (auto &[k, v] : q.get("env")->o) opt.env[k] = v.s;
    RunResult r;
    if (q.get("try")->b) r = hostTry(argv, opt);
    else r.out = hostRun(argv, opt);
    Json j = Json::object();
    j["status"] = Json(r.status), j["out"] = r.out, j["err"] = r.err;
    return j;
  };
}

void sourceInfo(const Fetched &f, AttrsBuilder &b, bool git) {
  b.add("outPath").mkStr(f.path, CtxSet{f.path});
  Str nh = f.locked.strOr("narHash", "");
  b.add("narHash").mkStr(nh.empty() ? treeHash(f.path) : nh);
  if (f.locked.strOr("type", "") == "git") b.add("submodules").mkBool(f.locked.get("submodules") && f.locked.get("submodules")->b);
  Str rev = f.locked.strOr("rev", "");
  if (rev.empty() && git) rev = Str(40, '0');
  if (!rev.empty()) b.add("rev").mkStr(rev), b.add("shortRev").mkStr(rev.substr(0, 7));
  if (auto *c = f.locked.get("revCount")) b.add("revCount").mkInt(c->i);
  else if (git) b.add("revCount").mkInt(0);
  for (auto &[k, v] : f.info.o) b.add(k).mkStr(v.s);
  if (auto *l = f.locked.get("lastModified")) {
    b.add("lastModified").mkInt(l->i);
    time_t t = l->i;
    char s[32];
    strftime(s, sizeof s, "%Y%m%d%H%M%S", gmtime(&t));
    b.add("lastModifiedDate").mkStr(s);
  }
}

// --- the builtins ---
static bool lockedInput(const Input &i) {
  Str t = i.strOr("type", "");
  return i.get("narHash") || (i.get("rev") && (t == "git" || t == "hg" || t == "github" || t == "gitlab" || t == "sourcehut"));
}
Str publicKeysText(Value &v, Pos p) {
  CtxSet c;
  return toJson(v, c, p).dump();
}
static Input inputFromValue(Value &v, Pos p, bool fetching = false) {
  Input i = Json::object();
  for (auto *x : forceAttrs(v, p)->sorted()) {
    force(*x->v, x->pos);
    auto &k = symName(x->name);
    CtxSet c;
    switch (x->v->tag()) {
      case tString:
      case tPath: i[k] = coerceStr(*x->v, c, x->pos, false, false); break;
      case tInt: i[k] = Json(x->v->i); break;
      case tBool: i[k] = Json(x->v->i != 0); break;
      case tList:
        if (fetching && k == "publicKeys") {
          i[k] = publicKeysText(*x->v, x->pos);
          break;
        }
        [[fallthrough]];
      default: throw EvalError("fetchTree argument '" + k + "' is " + typeName(*x->v) + " while a string, Boolean or integer is expected", x->pos);
    }
  }
  return i;
}
Str searchPathUrl(const Str &url) {   // an entry of NIX_PATH
  static std::map<Str, Str> seen;
  auto &r = seen[url];
  if (r.empty()) {
    if (startsWith(url, "flake:")) r = fetchInput(resolveRef(parseRef(url.substr(6), ""))).path;
    else r = fetchInput(parseRef("tarball+" + (startsWith(url, "channel:") ? "https://channels.nixos.org/" + url.substr(8) + "/nixexprs.tar.xz" : url), "")).path;
  }
  return r;
}
void registerFetchers(AttrsBuilder &b) {
  addPrimOp(b, "fetchTree", 1, [](Value **a, Pos p, Value &o) {
    force(*a[0], p);
    Input i;
    if (a[0]->tag() == tAttrs) {
      i = inputFromValue(*a[0], p, true);
      if (!i.get("type")) throw EvalError("argument to 'fetchTree' needs a 'type' attribute", p);
      if (i.get("name")) throw EvalError("argument 'name' isn’t supported in call to 'fetchTree'", p);
      if (i.str("type") == "hg" && i.get("dir")) throw EvalError("input attribute 'dir' not supported by scheme 'hg'", p);
      if (i.str("type") == "git" && !i.get("shallow")) i["shallow"] = Json(true);   // so it has no revCount, as in Nix
    } else i = parseRef(forceStrNoCtx(*a[0], p), "");
    if (conf.pure && !lockedInput(i)) throw EvalError("in pure evaluation mode, 'fetchTree' doesn't fetch unlocked input '" + showRef(i) + "'", p);
    checkUri(showRef(i));
    AttrsBuilder r;
    sourceInfo(fetchInput(i, true), r);
    r.into(o);
  });
  addPrimOp(b, "fetchGit", 1, [](Value **a, Pos p, Value &o) {
    force(*a[0], p);
    Str name = "source";
    Input i = Json::object();
    if (a[0]->tag() == tAttrs) {
      i = inputFromValue(*a[0], p, true);
      name = i.strOr("name", name), i.o.erase("name");
      checkName(name);
    } else {
      CtxSet c;
      i["url"] = coerceStr(*a[0], c, p, false, false);
    }
    i["type"] = "git";
    Str u = i.str("url");
    if (u.find("://") == Str::npos && u[0] != '/' && u.find('@') != Str::npos && u.find(':') != Str::npos) {   // user@host:path
      size_t c = u.find(':');
      i["url"] = "ssh://" + u.substr(0, c) + "/" + u.substr(c + 1);
    }
    if (auto *s = i.get("submodules"); !i.get("exportIgnore") && !(s && s->b)) i["exportIgnore"] = Json(true);
    if (conf.pure && !lockedInput(i)) throw EvalError("in pure evaluation mode, 'fetchGit' doesn't fetch unlocked input '" + showRef(i) + "'", p);
    checkUri(showRef(i));
    AttrsBuilder r;
    Fetched f = fetchInput(i, true);
    if (name != "source") f.path = store.addPath(name, f.path);
    sourceInfo(f, r, true);
    r.into(o);
  });
  auto fetch = [](bool unpack) {
    return [unpack](Value **a, Pos p, Value &o) {
      force(*a[0], p);
      Str url, name = unpack ? "source" : "", sha;
      if (a[0]->tag() == tAttrs) {
        for (auto *x : a[0]->at->sorted()) {
          auto &k = symName(x->name);
          if (k == "url") url = forceStrNoCtx(*x->v, x->pos);
          else if (k == "sha256") sha = forceStrNoCtx(*x->v, x->pos);
          else if (k == "name") name = forceStrNoCtx(*x->v, x->pos);
          else throw EvalError("unsupported argument '" + k + "' to '" + (unpack ? "fetchTarball" : "fetchurl") + "'", x->pos);
        }
      } else url = forceStrNoCtx(*a[0], p);
      if (url.empty()) throw EvalError("'url' argument required", p);
      if (startsWith(url, "channel:")) url = "https://channels.nixos.org/" + url.substr(8) + "/nixexprs.tar.xz";
      if (name.empty()) name = baseName(url);
      std::optional<Hash> want;
      if (!sha.empty()) want = parseHash(sha, sha.find('-') == Str::npos && sha.find(':') == Str::npos ? "sha256" : "");
      if (conf.pure && !want) throw EvalError(Str("in pure evaluation mode, '") + (unpack ? "fetchTarball" : "fetchurl") + "' requires a 'sha256' argument", p);
      Str r;
      if (want && store.valid(r = makeFixedPath(unpack, *want, name))) return o.mkStr(r, CtxSet{r});
      checkUri(url);
      Str key = Str(unpack ? "fetchTarball:" : "fetchurl:") + name + ":" + url;
      auto c = cached(key, false);
      if (c && store.valid(c->s) && !want) return o.mkStr(c->s, CtxSet{c->s});
      logMsg("downloading '" + url + "'...");
      TmpDir t;
      downloadFile(url, t.path + "/a");
      Str got = unpack ? store.addPath(name, unpackArchive(t.path + "/a", t.path + "/x", nullptr)) : store.addPath(name, t.path + "/a", false);
      if (want && got != r) {
        Hash h = unpack ? store.query(got)->hash : hashFile("sha256", t.path + "/a");
        throw EvalError("hash mismatch in file downloaded from '" + url + "':\n         specified: " + want->sri() + "\n         got:       " + h.sri(), p);
      }
      remember(key, Json(got));
      o.mkStr(got, CtxSet{got});
    };
  };
  addPrimOp(b, "fetchurl", 1, fetch(false));
  addPrimOp(b, "fetchTarball", 1, fetch(true));
  addPrimOp(b, "fetchMercurial", 1, [](Value **a, Pos p, Value &o) {
    force(*a[0], p);
    Input i = Json::object();
    i["type"] = "hg";
    Str name = "source", url, rev;
    bool haveRev = false;
    auto text = [](Value &v, Pos at) {
      CtxSet c;
      return coerceStr(v, c, at, false, false);
    };
    if (a[0]->tag() == tAttrs) {
      for (auto *x : a[0]->at->sorted()) {
        auto &k = symName(x->name);
        if (k == "url") url = text(*x->v, x->pos);
        else if (k == "rev") rev = forceStrNoCtx(*x->v, x->pos), haveRev = true;
        else if (k == "name") name = forceStrNoCtx(*x->v, x->pos);
        else throw EvalError("unsupported argument '" + k + "' to 'fetchMercurial'", x->pos);
      }
    } else url = text(*a[0], p);
    if (url.empty()) throw EvalError("'url' argument required", p);
    checkName(name);
    const bool hash = rev.size() == 40 && rev.find_first_not_of("0123456789abcdef") == Str::npos;
    if (conf.pure && !hash) throw EvalError("in pure evaluation mode, 'fetchMercurial' requires a Mercurial revision", p);
    i["url"] = url[0] == '/' ? "file://" + percentEncode(url, "/") : url;
    if (haveRev) i[hash ? "rev" : "ref"] = rev;
    checkUri(showRef(i));
    Fetched f = fetchInput(i, true);
    if (name != "source") f.path = store.addPath(name, f.path);
    AttrsBuilder r;
    r.add("outPath").mkStr(f.path, CtxSet{f.path});
    r.add("branch").mkStr(f.locked.strOr("ref", ""));
    rev = f.locked.strOr("rev", Str(40, '0'));
    r.add("rev").mkStr(rev), r.add("shortRev").mkStr(rev.substr(0, 12));
    if (auto *c = f.locked.get("revCount")) r.add("revCount").mkInt(c->i);
    r.into(o);
  });
  addPrimOp(b, "parseFlakeRef", 1, [](Value **a, Pos p, Value &o) {
    const Str r = forceStrNoCtx(*a[0], p);
    if (size_t h = r.find('#'); h != Str::npos) throw EvalError("unexpected fragment '" + r.substr(h + 1) + "' in flake reference '" + r + "'", p);
    jsonToValue(parseRef(r, ""), o);
  });
  addPrimOp(b, "flakeRefToString", 1, [](Value **a, Pos p, Value &o) { o.mkStr(showRef(inputFromValue(*a[0], p))); });
  addPrimOp(b, "getFlake", 1, [](Value **a, Pos p, Value &o) {
    Str s = forceStrNoCtx(*a[0], p);
    Input i = parseRef(s, "/");
    if (conf.pure && !lockedInput(i)) throw EvalError("cannot call 'getFlake' on unlocked flake reference '" + s + "' (use --impure to override)", p);
    checkUri(showRef(i));
    LockFlags f;
    f.write = false;
    callFlake(lockFlake(i, f), o);
  });
}
