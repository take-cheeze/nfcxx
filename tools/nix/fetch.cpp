#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <ctime>
#include <regex>

#include "build.hpp"
#include "flake.hpp"

// --- downloads ---
static Strs curlBase() {
  return {"curl", "--silent", "--show-error", "--fail", "--location", "--retry", "4", "--retry-connrefused", "--connect-timeout", "20", "--speed-limit", "1",
          "--speed-time", "120", "--proto", "=https,http,ftp,file", "--user-agent", "nfcxx-nix"};
}
Str downloadFile(const Str &url, const Str &dest, Json *immutable) {
  if (conf.offline) throw Error("cannot download '" + url + "' with --offline");
  Str hdr = dest + ".headers";
  Strs c = curlBase();
  for (auto &x : {Str("--output"), hostPath(dest), Str("--dump-header"), hostPath(hdr), Str("--"), url}) c.push_back(x);
  auto r = hostTry(c);
  if (r.status) throw Error("unable to download '" + url + "': " + trim(r.err));
  Str h = exists(hdr) ? readFile(hdr) : "";
  unlink(hdr.c_str());
  if (immutable) {
    std::smatch m;
    static const std::regex re("link:\\s*<([^>]*)>;\\s*rel=\"immutable\"", std::regex::icase);
    for (auto &l : splitStr(h, '\n'))
      if (std::regex_search(l, m, re)) *immutable = Json(m[1].str());
  }
  return h;
}
static int64_t newest(const Str &p, bool dirs) {   // DIRS: count the directories' own times too, as Nix does for path inputs
  struct stat st;
  if (lstat(p.c_str(), &st) < 0) sysErr("getting status of '" + p + "'");
  int64_t t = S_ISDIR(st.st_mode) && !dirs ? 0 : st.st_mtime;
  if (S_ISDIR(st.st_mode))
    for (auto &n : listDir(p)) t = std::max(t, newest(p + "/" + n, dirs));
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

// --- references ---
static bool isRev(const Str &s) { return (s.size() == 40 || s.size() == 64) && s.find_first_not_of("0123456789abcdef") == Str::npos; }
static bool archiveName(const Str &url) {
  Str u = url.substr(0, url.find('?'));
  for (auto *e : {".zip", ".tar", ".tgz", ".tar.gz", ".tar.xz", ".tar.bz2", ".tar.zst", ".tbz2", ".txz", ".tzst"})
    if (endsWith(u, e)) return true;
  return false;
}
static StrMap parseQuery(const Str &q) {
  StrMap r;
  for (auto &p : splitStr(q, '&')) {
    size_t e = p.find('=');
    if (e != Str::npos) r[percentDecode(p.substr(0, e))] = percentDecode(p.substr(e + 1));
  }
  return r;
}
Input indirectRef(const Str &id) {
  Input i = Json::object();
  i["type"] = "indirect", i["id"] = id;
  return i;
}
static void queryAttrs(Input &i, const StrMap &q, const StrSet &known, const Str &ref) {
  for (auto &[k, v] : q) {
    if (!known.count(k)) throw Error("flake reference '" + ref + "' has the unsupported parameter '" + k + "'");
    if (k == "revCount" || k == "lastModified") i[k] = Json((int64_t)std::stoll(v));
    else if (k == "submodules" || k == "shallow" || k == "allRefs" || k == "lfs" || k == "exportIgnore") i[k] = Json(v == "1" || v == "true");
    else i[k] = v;
  }
}
Input parseRef(const Str &ref, const Str &base, bool up) {
  static const std::regex id("([a-zA-Z][a-zA-Z0-9_-]*)(/([a-zA-Z0-9@][a-zA-Z0-9_.@/+-]*))?");
  std::smatch m;
  Input i = Json::object();
  size_t qm = ref.find('?');
  Str body = ref.substr(0, qm);
  StrMap q = qm == Str::npos ? StrMap() : parseQuery(ref.substr(qm + 1));
  auto refOrRev = [&](const Str &x) {
    if (isRev(x)) i["rev"] = x;
    else i["ref"] = x;
  };
  auto idRef = [&](const Str &s) {
    if (!std::regex_match(s, m, id)) return false;
    i["type"] = "indirect", i["id"] = m[1].str();
    if (m[3].matched) {
      Str r = m[3].str();
      size_t s2 = r.rfind('/');
      if (s2 != Str::npos && isRev(r.substr(s2 + 1))) i["ref"] = r.substr(0, s2), i["rev"] = r.substr(s2 + 1);
      else refOrRev(r);
    }
    return true;
  };
  if (qm == Str::npos && idRef(ref)) return i;
  size_t c = body.find(':');
  Str sch = c == Str::npos ? "" : body.substr(0, c), rest = c == Str::npos ? "" : body.substr(c + 1);
  if (sch.empty() || sch.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789+.-") != Str::npos) sch = "";
  StrSet common{"dir", "narHash", "rev", "ref", "revCount", "lastModified"};
  if (sch == "flake") {
    if (!idRef(rest)) throw Error("'" + ref + "' is not a valid flake reference");
    queryAttrs(i, q, common, ref);
    return i;
  }
  if (sch == "github" || sch == "gitlab" || sch == "sourcehut") {
    auto p = splitStr(rest, '/');
    if (p.size() < 2 || p[0].empty() || p[1].empty()) throw Error("'" + ref + "' is not a valid flake reference: expected '" + sch + ":OWNER/REPO'");
    i["type"] = sch, i["owner"] = percentDecode(p[0]), i["repo"] = percentDecode(p[1]);
    if (p.size() > 2) refOrRev(percentDecode(joinStr("/", Strs(p.begin() + 2, p.end()))));
    common.insert("host");
    queryAttrs(i, q, common, ref);
    if (i.get("ref") && i.get("rev")) throw Error("flake reference '" + ref + "' contains both a commit hash and a branch/tag name");
    return i;
  }
  if (startsWith(sch, "git+") || sch == "git") {
    i["type"] = "git";
    Str u = sch == "git" ? body : body.substr(4);
    if (startsWith(u, "file:") && !startsWith(u, "file:///")) u = "file://" + absPath(base + "/" + u.substr(startsWith(u, "file://") ? 7 : 5));
    for (auto *k : {"submodules", "shallow", "allRefs", "lfs", "exportIgnore", "name"}) common.insert(k);
    StrMap known, other;
    for (auto &[k, v] : q) (common.count(k) ? known : other)[k] = v;
    for (auto &[k, v] : other) u += (u.find('?') == Str::npos ? "?" : "&") + k + "=" + percentEncode(v, "/:");
    i["url"] = u;
    queryAttrs(i, known, common, ref);
    return i;
  }
  bool tar = startsWith(sch, "tarball+"), file = startsWith(sch, "file+");
  if (tar || file || sch == "http" || sch == "https" || sch == "file") {
    Str u = tar ? body.substr(8) : file ? body.substr(5) : body;
    i["type"] = tar || (!file && archiveName(u)) ? "tarball" : "file";
    StrMap known;
    Str rq;
    for (auto &[k, v] : q)
      if (common.count(k) || k == "name") known[k] = v;
      else rq += (rq.empty() ? "?" : "&") + percentEncode(k) + "=" + percentEncode(v, "/:");
    i["url"] = u + rq;
    queryAttrs(i, known, StrSet{"dir", "narHash", "rev", "ref", "revCount", "lastModified", "name"}, ref);
    return i;
  }
  if (sch == "path") {
    i["type"] = "path", i["path"] = percentDecode(startsWith(rest, "//") ? rest.substr(2) : rest);
    if (up && i.str("path")[0] != '/') i["path"] = absPath(base + "/" + i.str("path"));
    queryAttrs(i, q, common, ref);
    return i;
  }
  if (!sch.empty() && body.find('/') > c) throw Error("'" + ref + "' is not a supported flake reference: unknown type '" + sch + "'");
  // a path
  Str p = percentDecode(body.empty() ? "." : body);
  if (base.empty() || (p[0] != '/' && p[0] != '.')) throw Error("'" + ref + "' is not a valid flake reference");
  if (!up) {
    i["type"] = "path", i["path"] = p;
    queryAttrs(i, q, common, ref);
    return i;
  }
  p = p[0] == '/' ? canonPath(p) : canonPath(base + "/" + p);
  if (!isDir(p)) throw Error("path '" + p + "' is not a flake (because it's not a directory)");
  // upwards to a flake.nix, within the repository
  Str start = p, sub;
  while (!exists(p + "/flake.nix")) {
    if (p == "/" || exists(p + "/.git")) throw Error("path '" + start + "' is not part of a flake (neither it nor its parent directories contain a 'flake.nix' file)");
    p = dirName(p);
  }
  for (Str g = p;; g = dirName(g)) {
    if (exists(g + "/.git")) {
      i["type"] = "git", i["url"] = "file://" + percentEncode(g, "/");
      sub = p == g ? "" : p.substr(g == "/" ? 1 : g.size() + 1);
      if (!sub.empty()) i["dir"] = sub;
      queryAttrs(i, q, StrSet{"dir", "ref", "rev", "submodules", "shallow", "narHash"}, ref);
      return i;
    }
    if (g == "/") break;
  }
  i["type"] = "path", i["path"] = p;
  queryAttrs(i, q, common, ref);
  return i;
}
Str showRef(const Input &in) {
  Str t = in.strOr("type", ""), r;
  StrMap q;
  auto tail = [&] {
    if (auto *x = in.get("ref")) r += "/" + x->s;
    if (auto *x = in.get("rev")) r += "/" + x->s;
  };
  if (t == "indirect") r = "flake:" + in.str("id"), tail();
  else if (t == "github" || t == "gitlab" || t == "sourcehut") {
    r = t + ":" + percentEncode(in.str("owner"), "~") + "/" + in.str("repo");
    tail();
    if (in.get("host")) q["host"] = in.str("host");
  } else if (t == "path") r = "path:" + percentEncode(in.str("path"), "/");
  else {
    Str u = in.strOr("url", "");
    r = t == "git" && !startsWith(u, "git:") ? "git+" + u : t == "tarball" && !archiveName(u) ? "tarball+" + u : u;
    for (auto *k : {"ref", "rev"})
      if (t == "git" && in.get(k)) q[k] = in.str(k);
    if (auto *x = in.get("submodules"); x && x->b) q["submodules"] = "1";
  }
  if (in.get("dir")) q["dir"] = in.str("dir");
  if (in.get("narHash") && t != "git" && t != "indirect") q["narHash"] = in.str("narHash");
  for (auto &[k, v] : q) r += (r.find('?') == Str::npos ? "?" : "&") + k + "=" + percentEncode(v, "/:");
  return r;
}

// --- a cache of what mutable references pointed to, for an hour as in Nix (tarball-ttl) ---
static Str cacheFile(const Str &key) { return "/nix/var/nix/nfcxx-cache/" + hashString("sha256", key).hex().substr(0, 40) + ".json"; }
static std::optional<Json> cached(const Str &key, bool forever) {
  if (conf.refresh && !forever) return {};
  Str f = cacheFile(key);
  struct stat st;
  if (stat(f.c_str(), &st) < 0 || (!forever && !conf.offline && st.st_mtime + 3600 < time(nullptr))) return {};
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

// --- registries ---
static std::vector<Json> registries() {
  std::vector<Json> r;
  Str home = getEnv("HOME");
  for (auto &f : {getEnv("XDG_CONFIG_HOME", home + "/.config") + "/nix/registry.json", Str("/etc/nix/registry.json")})
    if (exists(f)) r.push_back(Json::parse(readFile(f)));
  Str g = conf.flakeRegistry;
  if (g.empty()) return r;
  if (g[0] == '/') r.push_back(Json::parse(readFile(g)));
  else if (auto c = cached("registry:" + g, false)) r.push_back(*c);
  else {
    TmpDir t;
    downloadFile(g, t.path + "/r");
    r.push_back(Json::parse(readFile(t.path + "/r")));
    remember("registry:" + g, r.back());
  }
  return r;
}
Input resolveRef(const Input &in0) {
  Input in = in0;
  static std::optional<std::vector<Json>> regs;
  for (int n = 0; in.strOr("type", "") == "indirect"; n++) {
    if (n > 100) throw Error("cycle detected in flake registry for '" + showRef(in0) + "'");
    if (!regs) regs = registries();
    bool hit = false;
    for (auto &r : *regs) {
      auto *l = r.get("flakes");
      if (!l) continue;
      for (auto &e : l->a) {
        auto *f = e.get("from"), *t = e.get("to");
        if (!f || !t || f->strOr("id", "") != in.str("id")) continue;
        bool exact = f->get("ref") || f->get("rev");
        if (exact && (f->strOr("ref", "") != in.strOr("ref", "") || f->strOr("rev", "") != in.strOr("rev", ""))) continue;
        Input o = *t;
        if (!exact) {
          if (in.get("ref")) o["ref"] = in.str("ref"), o.o.erase("rev");
          if (in.get("rev")) {
            o["rev"] = in.str("rev");
            if (o.strOr("type", "") != "git") o.o.erase("ref");
          }
        }
        if (in.get("dir")) o["dir"] = in.str("dir");
        in = o, hit = true;
        break;
      }
      if (hit) break;
    }
    if (!hit) throw Error("cannot find flake '" + showRef(in) + "' in the flake registries");
  }
  return in;
}

// --- fetching ---
static Str addSource(const Str &dir) { return store.addPath("source", dir); }
static Str treeHash(const Str &sp) { return store.query(sp)->hash.sri(); }

static Fetched fetchForge(const Input &in) {
  Str t = in.str("type"), o = in.str("owner"), r = in.str("repo"), rev = in.strOr("rev", ""), want = rev.empty() ? in.strOr("ref", "HEAD") : rev, url;
  if (t == "github") {
    Str h = in.strOr("host", "github.com");
    url = h == "github.com" ? "https://codeload.github.com/" + o + "/" + r + "/tar.gz/" + percentEncode(want, "/") : "https://" + h + "/" + o + "/" + r + "/archive/" + percentEncode(want, "/") + ".tar.gz";
  } else if (t == "gitlab")
    url = "https://" + in.strOr("host", "gitlab.com") + "/api/v4/projects/" + percentEncode(o) + "%2F" + percentEncode(r) + "/repository/archive.tar.gz?sha=" + percentEncode(want);
  else url = "https://" + in.strOr("host", "git.sr.ht") + "/" + o + "/" + r + "/archive/" + percentEncode(want, "/") + ".tar.gz";
  Str key = "forge:" + url;
  Fetched f;
  if (auto c = cached(key, !rev.empty()); c && store.valid(c->str("path"))) return {c->str("path"), *c->get("locked"), Json::object()};
  logMsg("fetching '" + showRef(in) + "'...");
  TmpDir tmp;
  downloadFile(url, tmp.path + "/a.tar.gz");
  Str got = archiveCommit(tmp.path + "/a.tar.gz");
  if (rev.empty()) rev = got;
  if (!isRev(rev)) throw Error("cannot tell the commit of '" + showRef(in) + "' from its archive");
  if (!got.empty() && got != rev) throw Error("the archive of '" + showRef(in) + "' holds commit " + got);
  int64_t lm = 0;
  Str top = unpackArchive(tmp.path + "/a.tar.gz", tmp.path + "/x", &lm);
  f.path = addSource(top);
  f.locked = Json::object();
  for (auto *k : {"type", "owner", "repo", "host"})
    if (in.get(k)) f.locked[k] = in.str(k);
  f.locked["rev"] = rev, f.locked["lastModified"] = Json(lm), f.locked["narHash"] = treeHash(f.path);
  Json c = Json::object();
  c["path"] = f.path, c["locked"] = f.locked;
  remember(key, c);
  if (in.strOr("rev", "").empty()) {   // the commit itself is now known too
    Str u2 = replaceAll(url, percentEncode(want, t == "gitlab" ? "" : "/"), rev);
    if (endsWith(url, percentEncode(want, "/"))) remember("forge:" + url.substr(0, url.size() - percentEncode(want, "/").size()) + rev, c);
  }
  return f;
}

static Fetched fetchTarballInput(const Input &in) {
  Str url = in.str("url"), key = in.str("type") + ":" + url;
  if (auto c = cached(key, false); c && store.valid(c->str("path"))) return {c->str("path"), *c->get("locked"), Json::object()};
  logMsg("downloading '" + url + "'...");
  TmpDir tmp;
  Json imm;
  downloadFile(url, tmp.path + "/a", &imm);
  Fetched f;
  f.locked = in;
  f.locked.o.erase("dir");
  if (in.str("type") == "file") f.path = store.addPath("source", tmp.path + "/a");
  else {
    int64_t lm = 0;
    f.path = addSource(unpackArchive(tmp.path + "/a", tmp.path + "/x", &lm));
    if (imm.kind == Json::String) {
      Str was = in.strOr("rev", "");
      f.locked = parseRef("tarball+" + imm.s, "");
      if (!was.empty() && f.locked.strOr("rev", was) != was) throw Error("'" + url + "' now serves revision " + f.locked.str("rev"));
    }
    if (!f.locked.get("lastModified")) f.locked["lastModified"] = Json(lm);
  }
  f.locked["narHash"] = treeHash(f.path);
  Json c = Json::object();
  c["path"] = f.path, c["locked"] = f.locked;
  remember(key, c);
  return f;
}

static Str gitOut(const Str &dir, Strs args) {
  Strs a{"git", "-C", hostPath(dir), "-c", "core.quotePath=false"};
  a.insert(a.end(), args.begin(), args.end());
  return trim(hostRun(a));
}
static Fetched fetchGit(const Input &in) {
  Str url = in.str("url"), rev = in.strOr("rev", ""), ref = in.strOr("ref", "");
  bool subs = in.get("submodules") && in.get("submodules")->b, shallow = in.get("shallow") && in.get("shallow")->b;
  if (url.find("://") == Str::npos && !url.empty() && url[0] == '/') url = "file://" + url;
  // git reads URLs that start with "-" as options, and ext:: ones as commands
  if (url.empty() || url[0] == '-' || url.find("::") != Str::npos) throw Error("invalid Git URL '" + url + "'");
  if (!ref.empty() && (ref[0] == '-' || ref.find("..") != Str::npos || ref.find_first_of(" ~^:?*[\\\n") != Str::npos)) throw Error("invalid Git branch/tag name '" + ref + "'");
  if (!rev.empty() && !isRev(rev)) throw Error("'" + rev + "' is not a Git commit hash");
  Fetched f;
  f.locked = Json::object(), f.info = Json::object();
  f.locked["type"] = "git", f.locked["url"] = url;
  if (subs) f.locked["submodules"] = Json(true);
  if (shallow) f.locked["shallow"] = Json(true);
  Str local = startsWith(url, "file://") ? percentDecode(url.substr(7)) : "";
  local = local.substr(0, local.find('?'));
  if (!local.empty() && ref.empty() && rev.empty() && exists(local + "/.git")) {
    auto head = hostTry({"git", "-C", hostPath(local), "rev-parse", "--verify", "HEAD^{commit}"});
    bool dirty = head.status || !gitOut(local, {"status", "--porcelain", "--untracked-files=no", subs ? "--ignore-submodules=none" : "--ignore-submodules=all"}).empty();
    if (dirty) {
      if (conf.warnDirty) warnMsg("Git tree '" + local + "' is dirty");
      Strs ls{"git", "-C", hostPath(local), "ls-files", "-z", "--cached"};
      if (subs) ls.push_back("--recurse-submodules");
      TmpDir tmp;
      Str x = tmp.path + "/x";
      mkdirs(x);
      for (auto &n : splitStr(hostRun(ls), '\0')) {
        struct stat st;
        if (n.empty() || lstat((local + "/" + n).c_str(), &st) < 0 || S_ISDIR(st.st_mode)) continue;   // deleted, or a submodule
        mkdirs(dirName(x + "/" + n));
        if (!exists(x + "/" + n)) copyTree(local + "/" + n, x + "/" + n);
      }
      f.path = addSource(x);
      f.locked["narHash"] = treeHash(f.path);
      f.locked["lastModified"] = Json(head.status ? (int64_t)0 : (int64_t)std::stoll(gitOut(local, {"log", "-1", "--format=%ct", "--no-show-signature", "HEAD"})));
      if (!head.status) {
        Str h = trim(head.out);
        f.info["dirtyRev"] = h + "-dirty", f.info["dirtyShortRev"] = h.substr(0, 7) + "-dirty";
      }
      return f;
    }
    rev = trim(head.out);
    auto br = hostTry({"git", "-C", hostPath(local), "symbolic-ref", "HEAD"});
    ref = br.status ? "HEAD" : trim(br.out);
    url = "file://" + local;
  }
  Str repo = "/nix/var/nix/nfcxx-cache/git/" + hashString("sha256", url).hex().substr(0, 32);
  FileLock l(repo + ".lock");
  if (!exists(repo + "/HEAD")) {
    hostRun({"git", "init", "--quiet", "--bare", hostPath(repo)});
    // files are taken as committed: no line-end conversion and no filters, whatever .gitattributes says
    mkdirs(repo + "/info");
    writeFile(repo + "/info/attributes", "* -text -eol -filter -ident -working-tree-encoding -export-ignore -export-subst\n");
  }
  Str src = local.empty() ? url : hostPath(local);
  if (ref.empty()) {
    if (auto c = cached("githead:" + url, false)) ref = c->s;
    else {
      Str out = hostRun({"git", "ls-remote", "--symref", "--", src, "HEAD"});
      ref = startsWith(out, "ref: ") ? out.substr(5, out.find_first_of("\t\n") - 5) : "HEAD";
      remember("githead:" + url, Json(ref));
    }
  }
  bool have = !rev.empty() && hostTry({"git", "-C", hostPath(repo), "cat-file", "-e", rev + "^{commit}"}).status == 0;
  if (!have) {
    Str key = "gitref:" + url + " " + ref;
    auto c = rev.empty() ? cached(key, false) : std::nullopt;
    if (c && hostTry({"git", "-C", hostPath(repo), "cat-file", "-e", c->s + "^{commit}"}).status == 0) rev = c->s;
    else {
      logMsg("fetching Git repository '" + url + "'...");
      Str full = startsWith(ref, "refs/") || ref == "HEAD" ? ref : "refs/heads/" + ref;
      Strs base{"git", "-C", hostPath(repo), "fetch", "--quiet", "--force", "--no-write-fetch-head"};
      if (shallow) base.push_back("--depth=1");
      auto fetch = [&](const Str &spec) {
        Strs a = base;
        a.push_back("--"), a.push_back(src), a.push_back(spec);
        return hostTry(a);
      };
      auto r = !rev.empty() && shallow ? fetch(rev) : fetch(full + ":refs/nfcxx/head");
      if (r.status && full != ref) {   // a tag
        auto r2 = fetch("refs/tags/" + ref + ":refs/nfcxx/head");
        if (!r2.status) r = r2;
      }
      if (rev.empty()) {
        if (r.status) throw Error("cannot fetch '" + ref + "' of Git repository '" + url + "': " + trim(r.err));
        rev = gitOut(repo, {"rev-parse", "refs/nfcxx/head^{commit}"});
        remember(key, Json(rev));
      } else if (hostTry({"git", "-C", hostPath(repo), "cat-file", "-e", rev + "^{commit}"}).status) {
        r = fetch(rev);
        if (r.status) throw Error("Git revision '" + rev + "' does not exist in ref '" + ref + "' of '" + url + "': " + trim(r.err));
      }
    }
  }
  Str key = "gitrev:" + rev + (subs ? ":sub:" + url : "");
  auto c = cached(key, true);
  if (c && store.valid(c->s)) f.path = c->s;
  else {
    TmpDir tmp;
    Str x = tmp.path + "/x";
    mkdirs(x);
    RunOpts o;
    o.env["GIT_INDEX_FILE"] = hostPath(tmp.path + "/index");
    if (!subs) {
      // files as they are in the repository: a private git directory, whose own attributes turn all conversions off
      Str g = hostPath(tmp.path + "/g");
      hostRun({"git", "init", "--quiet", "--bare", "--template=", g});
      mkdirs(tmp.path + "/g/info");
      mkdirs(tmp.path + "/g/objects/info");
      writeFile(tmp.path + "/g/objects/info/alternates", gitOut(repo, {"rev-parse", "--path-format=absolute", "--git-path", "objects"}) + "\n");
      writeFile(tmp.path + "/g/info/attributes", "* -text -eol -crlf -ident -filter -working-tree-encoding\n");
      Strs git{"git", "--git-dir=" + g, "--work-tree=" + hostPath(x), "-c", "core.autocrlf=false", "-c", "core.symlinks=true"};
      auto run = [&](Strs a) {
        Strs c = git;
        c.insert(c.end(), a.begin(), a.end());
        o.cwd = hostPath(x);
        hostRun(c, o);
      };
      run({"read-tree", rev});
      run({"checkout-index", "--all"});
    } else {
      Str h = hostPath(x);
      hostRun({"git", "init", "--quiet", h});
      hostRun({"git", "-C", h, "fetch", "--quiet", hostPath(repo), "+refs/*:refs/*"});
      if (local.empty()) hostRun({"git", "-C", h, "remote", "add", "origin", url});
      else hostRun({"git", "-C", h, "remote", "add", "origin", src});
      hostRun({"git", "-C", h, "-c", "advice.detachedHead=false", "checkout", "--quiet", rev});
      hostRun({"git", "-C", h, "submodule", "--quiet", "update", "--init", "--recursive"});
      std::function<void(const Str &)> strip = [&](const Str &d) {
        for (auto &n : listDir(d)) {
          struct stat st;
          if (n == ".git") removeAll(d + "/" + n);
          else if (lstat((d + "/" + n).c_str(), &st) == 0 && S_ISDIR(st.st_mode)) strip(d + "/" + n);
        }
      };
      strip(x);
    }
    f.path = addSource(x);
    remember(key, Json(f.path));
  }
  if (ref != "HEAD" || in.get("ref")) f.locked["ref"] = ref;
  f.locked["rev"] = rev, f.locked["narHash"] = treeHash(f.path);
  f.locked["lastModified"] = Json((int64_t)std::stoll(gitOut(repo, {"log", "-1", "--format=%ct", "--no-show-signature", rev})));
  if (!shallow) f.locked["revCount"] = Json((int64_t)std::stoll(gitOut(repo, {"rev-list", "--count", rev})));
  return f;
}

Fetched fetchInput(const Input &in0) {
  Input in = resolveRef(in0);
  Str nh = in.strOr("narHash", "");
  Fetched f;
  if (!nh.empty()) {   // the content is known: it may be here already
    Str p = makeFixedPath(true, parseHash(nh, ""), "source");
    if (store.valid(p)) return {p, in, Json::object()};
  }
  Str t = in.strOr("type", "");
  Str dir = in.strOr("dir", "");
  if (t == "github" || t == "gitlab" || t == "sourcehut") f = fetchForge(in);
  else if (t == "tarball" || t == "file") f = fetchTarballInput(in);
  else if (t == "git") f = fetchGit(in);
  else if (t == "path") {
    Str p = in.str("path");
    if (p.empty() || p[0] != '/') throw Error("cannot fetch input '" + showRef(in) + "' because it uses a relative path");
    p = canonPath(p);
    if (isStorePath(p) && store.valid(p)) f.path = p;   // already a tree in the store
    else {
      if (!isDir(p)) throw Error("path '" + p + "' does not exist or is not a directory");
      f.path = addSource(p);
    }
    f.locked = in;
    f.locked["narHash"] = treeHash(f.path);
    if (!f.locked.get("lastModified")) f.locked["lastModified"] = Json(newest(p, true));
  } else if (t == "mercurial" || t == "hg") throw Error("Mercurial inputs are not supported");
  else throw Error("input type '" + t + "' is not supported");
  if (!nh.empty() && f.locked.str("narHash") != nh)
    throw Error("NAR hash mismatch in input '" + showRef(in) + "', expected '" + nh + "' but got '" + f.locked.str("narHash") + "'");
  if (!dir.empty()) f.locked["dir"] = dir;
  if (f.info.kind != Json::Object) f.info = Json::object();
  return f;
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
  return i.get("narHash") || (i.get("rev") && (t == "git" || t == "github" || t == "gitlab" || t == "sourcehut"));
}
static Input inputFromValue(Value &v, Pos p) {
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
      i = inputFromValue(*a[0], p);
      if (!i.get("type")) throw EvalError("argument to 'fetchTree' needs a 'type' attribute", p);
    } else i = parseRef(forceStrNoCtx(*a[0], p), "");
    if (conf.pure && !lockedInput(i)) throw EvalError("in pure evaluation mode, 'fetchTree' doesn't fetch unlocked input '" + showRef(i) + "'", p);
    AttrsBuilder r;
    sourceInfo(fetchInput(i), r);
    r.into(o);
  });
  addPrimOp(b, "fetchGit", 1, [](Value **a, Pos p, Value &o) {
    force(*a[0], p);
    Input i = Json::object();
    if (a[0]->tag() == tAttrs) {
      i = inputFromValue(*a[0], p);
      i.o.erase("name"), i.o.erase("allRefs");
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
    if (conf.pure && !lockedInput(i)) throw EvalError("in pure evaluation mode, 'fetchGit' doesn't fetch unlocked input '" + showRef(i) + "'", p);
    AttrsBuilder r;
    sourceInfo(fetchInput(i), r, true);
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
  addPrimOp(b, "fetchMercurial", 1, [](Value **, Pos p, Value &) { throw EvalError("'fetchMercurial' is not supported", p); });
  addPrimOp(b, "parseFlakeRef", 1, [](Value **a, Pos p, Value &o) { jsonToValue(parseRef(forceStrNoCtx(*a[0], p), ""), o); });
  addPrimOp(b, "flakeRefToString", 1, [](Value **a, Pos p, Value &o) { o.mkStr(showRef(inputFromValue(*a[0], p))); });
  addPrimOp(b, "getFlake", 1, [](Value **a, Pos p, Value &o) {
    Str s = forceStrNoCtx(*a[0], p);
    Input i = parseRef(s, "/");
    if (conf.pure && !lockedInput(i)) throw EvalError("cannot call 'getFlake' on unlocked flake reference '" + s + "' (use --impure to override)", p);
    LockFlags f;
    f.write = false;
    callFlake(lockFlake(i, f), o);
  });
}
