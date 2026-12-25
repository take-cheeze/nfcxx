// Downloads (web.hpp) with the user's netrc file, the access tokens of github:, gitlab: and sourcehut: inputs (docs/notes/nix.md,
// "Private inputs"), and ahead of time for several inputs at once. A token leaves this process only for the download process: it is in no
// argument, file, message, cache key or reply to the Ruby part.
#include <sys/stat.h>
#include <unistd.h>

#include <future>
#include <regex>

#include "flake.hpp"
#include "helper.hpp"
#include "web.hpp"

static WebReq request(const Str &url, const Str &dest) {
  if (conf.offline) throw Error("cannot download '" + url + "' with --offline");
  WebReq r;
  r.url = url, r.output = dest, r.refused = true;
  return r;
}
Str downloadFile(const Str &url, const Str &dest, Json *immutable, Str *effective) {
  WebReq q = request(url, dest);
  q.wantHeaders = true;
  WebAnswer r = webRun(q);
  if (r.code) throw Error("unable to download '" + url + "': " + r.error);
  if (effective) *effective = r.url;
  const Str &h = r.headers;
  if (immutable) {
    std::smatch m;
    static const std::regex re("link:\\s*<([^>]*)>;\\s*rel=\"immutable\"", std::regex::icase);
    for (auto &l : splitStr(h, '\n'))
      if (std::regex_search(l, m, re)) *immutable = Json(m[1].str());
  }
  return h;
}

// --- access tokens ---
// the token for SCOPE, "HOST/OWNER/REPO": of the entries that name it or a part of it that ends before a "/", the longest
static Str tokenFor(const Str &scope) {
  Str best, r;
  for (auto &[k, v] : conf.accessTokens)
    if (k.size() > best.size() && startsWith(scope, k) && (scope.size() == k.size() || scope[k.size()] == '/')) best = k, r = v;
  return r;
}
// the header that a forge wants, "" without a (usable) token
static Str tokenHeader(const Str &type, const Str &scope) {
  Str t = tokenFor(scope);
  if (t.empty()) return "";
  for (unsigned char c : t)
    if (c < 33 || c == 127) throw Error("the access token for '" + scope + "' has characters that no token can have");
  if (type == "github") return "Authorization: token " + t;
  if (type != "gitlab") return "Authorization: Bearer " + t;
  if (startsWith(t, "OAuth2:")) return "Authorization: Bearer " + t.substr(7);
  if (startsWith(t, "PAT:")) return "Private-token: " + t.substr(4);
  static std::set<Str> told;
  if (told.insert(scope).second) warnMsg("the access token for '" + scope + "' is not used: one for GitLab is written as OAuth2:TOKEN or PAT:TOKEN");
  return "";
}
// scheme://host:port of URL
static Str originOf(const Str &url) {
  size_t p = url.find("://");
  return p == Str::npos ? "" : url.substr(0, url.find_first_of("/?#", p + 3));
}
// libcurl can take a header of its user's along to other hosts that it is sent to, so redirects are followed here: the token stays with the
// server that it is for. An address that a forge sends us to can hold a secret of its own and is not shown either.
static void downloadWithToken(const Str &url, const Str &header, const Str &dest) {
  Str at = url;
  bool secret = true;
  for (int n = 0; n < 10; n++) {
    WebReq q = request(url, dest);
    q.url = at, q.redirects = 0;
    if (secret) q.headers = {header};
    WebAnswer r = webRun(q);
    if (r.code) throw Error("unable to download '" + url + "': " + r.error);
    if (r.status / 100 != 3 || r.redirect.empty()) return;
    const Str to = r.redirect;
    if (!startsWith(to, "https://") && !(startsWith(to, "http://") && startsWith(at, "http://")))
      throw Error("unable to download '" + url + "': the server sends us to an address that is not https");
    secret = secret && originOf(to) == originOf(url);
    at = to;
  }
  throw Error("unable to download '" + url + "': too many redirects");
}

// --- the requests of scripts/nfcxx-nix-fetch.rb ---
// {url, and for a forge type and scope}
static Str headerFor(const Json &q) {
  Str scope = q.strOr("scope", "");
  return scope.empty() ? "" : tokenHeader(q.str("type"), scope);
}
static Json download(const Json &q, const Str &header, const Str &dest) {
  const Str &url = q.str("url");
  Json immutable;
  if (header.empty()) return downloadFile(url, dest, &immutable), immutable;
  Str host = splitStr(q.str("scope"), '/')[0];
  if (originOf(url) != "https://" + Str(host == "github.com" ? "api.github.com" : host)) throw Error("'" + url + "' is not at '" + host + "', which its access token is for");
  downloadWithToken(url, header, dest);
  return immutable;
}
// Downloads that were started before their input's turn. The order of everything else, messages and errors too, stays as it is.
struct Early {
  TmpDir dir;
  std::future<Json> done;
};
static std::map<Str, std::unique_ptr<Early>> early;
void earlyEnd() {
  for (auto &[k, e] : early)
    if (e->done.valid()) e->done.wait();
  early.clear();
}
void registerDownloadOps() {
  auto &o = helperOps;
  o["hasToken"] = [](const Json &q) { return Json(!headerFor(q).empty()); };
  o["early"] = [](const Json &q) {
    if (conf.offline) return Json();
    for (auto &x : q.get("downloads")->a) {
      auto &e = early[x.str("url")];
      if (e || early.size() > (size_t)conf.downloads) continue;
      e = std::make_unique<Early>();
      e->done = std::async(std::launch::async, [x, header = headerFor(x), to = e->dir.path + "/f"] { return download(x, header, to); });
    }
    std::erase_if(early, [](auto &x) { return !x.second; });
    return Json();
  };
  o["download"] = [](const Json &q) {
    const Str &dest = q.str("dest");
    auto it = early.find(q.str("url"));
    if (it == early.end()) return download(q, headerFor(q), dest);
    auto e = std::move(it->second);
    early.erase(it);
    Json r = e->done.get();
    if (rename((e->dir.path + "/f").c_str(), dest.c_str()) < 0) sysErr("moving a download to '" + dest + "'");
    return r;
  };
  o["request"] = [](const Json &q) {   // a download with more to say: null, or what went wrong
    if (conf.offline) return Json("not possible with --offline");
    const Str &dest = q.str("dest");
    WebReq r = request(q.str("url"), dest);
    for (auto &h : q.get("headers")->a) r.headers.push_back(h.s);
    if (auto *body = q.get("post"); body && body->kind == Json::String) r.post = body->s;
    WebAnswer a = webRun(r);
    return a.code ? Json(a.error) : Json();
  };
}
