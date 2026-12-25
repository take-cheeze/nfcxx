// The settings: nix.conf, NIX_CONFIG, options (docs/notes/nix.md, "Compatibility").
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <algorithm>
#include <mutex>
#include <thread>

#include "profile.hpp"

struct Setting {
  const char *name;
  char kind;             // boolean, number, string, list or object
  const char *def;       // as JSON, of those that Config has in "other"
  const char *aliases;
};
// all of stock Nix 2.34. docs/notes/nix.md says which of them change nothing here
static const Setting settings[] = {
    {"abort-on-warn", 'b', "false", ""}, {"accept-flake-config", 'b', "", ""}, {"access-tokens", 'o', "", ""}, {"allow-dirty", 'b', "true", ""},
    {"allow-dirty-locks", 'b', "false", ""}, {"allow-import-from-derivation", 'b', "", ""}, {"allow-new-privileges", 'b', "false", ""},
    {"allow-symlinked-store", 'b', "false", ""}, {"allow-unsafe-native-code-during-evaluation", 'b', "false", ""},
    {"allowed-impure-host-deps", 'l', "[]", ""}, {"allowed-uris", 'l', "[]", ""}, {"allowed-users", 'l', "[\"*\"]", ""},
    {"always-allow-substitutes", 'b', "false", ""}, {"auto-allocate-uids", 'b', "false", ""}, {"auto-optimise-store", 'b', "false", ""},
    {"bash-prompt", 's', "", ""}, {"bash-prompt-prefix", 's', "", ""}, {"bash-prompt-suffix", 's', "", ""}, {"build-dir", 's', "\"\"", ""},
    {"build-hook", 'l', "[\"nix\", \"__build-remote\"]", ""}, {"build-poll-interval", 'n', "5", ""}, {"build-users-group", 's', "\"\"", ""},
    {"builders", 's', "", ""}, {"builders-use-substitutes", 'b', "", ""}, {"commit-lock-file-summary", 's', "", "commit-lockfile-summary"},
    {"compress-build-log", 'b', "true", "build-compress-log"}, {"connect-timeout", 'n', "", ""}, {"cores", 'n', "", "build-cores"},
    {"debugger-on-trace", 'b', "false", ""}, {"debugger-on-warn", 'b', "false", ""}, {"diff-hook", 's', "\"\"", ""},
    {"download-attempts", 'n', "", ""}, {"download-buffer-size", 'n', "1048576", ""}, {"download-speed", 'n', "0", ""},
    {"eval-attrset-update-layer-rhs-threshold", 'n', "16", ""}, {"eval-cache", 'b', "true", ""}, {"eval-profile-file", 's', "\"nix.profile\"", ""},
    {"eval-profiler", 's', "\"disabled\"", ""}, {"eval-profiler-frequency", 'n', "99", ""}, {"eval-system", 's', "\"\"", ""},
    {"experimental-features", 'l', "", ""}, {"external-builders", 'l', "[]", ""}, {"extra-platforms", 'l', "", ""},
    {"fallback", 'b', "", "build-fallback"}, {"filter-syscalls", 'b', "true", ""}, {"flake-registry", 's', "", ""},
    {"fsync-metadata", 'b', "true", ""}, {"fsync-store-paths", 'b', "false", ""}, {"gc-reserved-space", 'n', "8388608", ""},
    {"hashed-mirrors", 'l', "[]", ""}, {"http-connections", 'n', "", "binary-caches-parallel-connections"}, {"http2", 'b', "", ""},
    {"id-count", 'n', "8388608", ""}, {"ignore-try", 'b', "false", ""},
    {"ignored-acls", 'l', "[\"security.csm\", \"security.selinux\", \"system.nfs4_acl\"]", ""},
    {"impersonate-linux-26", 'b', "false", "build-impersonate-linux-26"}, {"impure-env", 'o', "{}", ""}, {"json-log-path", 's', "\"\"", ""},
    {"keep-build-log", 'b', "true", "build-keep-log"}, {"keep-derivations", 'b', "", "gc-keep-derivations"},
    {"keep-env-derivations", 'b', "false", "env-keep-derivations"}, {"keep-failed", 'b', "", ""}, {"keep-going", 'b', "", ""},
    {"keep-outputs", 'b', "", "gc-keep-outputs"}, {"lint-absolute-path-literals", 's', "\"ignore\"", ""},
    {"lint-short-path-literals", 's', "\"ignore\"", ""}, {"lint-url-literals", 's', "\"ignore\"", ""}, {"log-lines", 'n', "", ""},
    {"max-build-log-size", 'n', "", "build-max-log-size"}, {"max-call-depth", 'n', "10000", ""}, {"max-free", 'n', "9223372036854775807", ""},
    {"max-jobs", 'n', "", "build-max-jobs"}, {"max-silent-time", 'n', "", "build-max-silent-time"},
    {"max-substitution-jobs", 'n', "", "substitution-max-jobs"}, {"min-free", 'n', "0", ""}, {"min-free-check-interval", 'n', "5", ""},
    {"nar-buffer-size", 'n', "33554432", ""}, {"narinfo-cache-meta-ttl", 'n', "604800", ""}, {"narinfo-cache-negative-ttl", 'n', "3600", ""},
    {"narinfo-cache-positive-ttl", 'n', "2592000", ""}, {"netrc-file", 's', "", ""}, {"nix-path", 'l', "", ""},
    {"nix-shell-always-looks-for-shell-nix", 'b', "true", ""}, {"nix-shell-shebang-arguments-relative-to-script", 'b', "true", ""},
    {"plugin-files", 'l', "[]", ""}, {"post-build-hook", 's', "", ""}, {"pre-build-hook", 's', "\"\"", ""},
    {"preallocate-contents", 'b', "false", ""}, {"print-missing", 'b', "true", ""}, {"pure-eval", 'b', "", ""},
    {"require-drop-supplementary-groups", 'b', "true", ""}, {"require-sigs", 'b', "", ""}, {"restrict-eval", 'b', "false", ""},
    {"run-diff-hook", 'b', "false", ""}, {"sandbox", 's', "", "build-use-chroot build-use-sandbox"}, {"sandbox-build-dir", 's', "\"/build\"", ""},
    {"sandbox-dev-shm-size", 's', "\"50%\"", ""}, {"sandbox-fallback", 'b', "true", ""},
    {"sandbox-paths", 'o', "", "build-chroot-dirs build-sandbox-paths"}, {"secret-key-files", 'l', "", ""}, {"show-trace", 'b', "", ""},
    {"ssl-cert-file", 's', "", ""}, {"stalled-download-timeout", 'n', "300", ""}, {"start-id", 'n', "872415232", ""}, {"store", 's', "\"auto\"", ""},
    {"substitute", 'b', "", "build-use-substitutes"}, {"substituters", 'l', "", "binary-caches"}, {"sync-before-registering", 'b', "false", ""},
    {"system", 's', "", ""}, {"system-features", 'l', "", ""}, {"tarball-ttl", 'n', "", ""}, {"timeout", 'n', "", "build-timeout"},
    {"trace-function-calls", 'b', "false", ""}, {"trace-import-from-derivation", 'b', "false", ""}, {"trace-verbose", 'b', "false", ""},
    {"trust-tarballs-from-git-forges", 'b', "true", ""}, {"trusted-public-keys", 'l', "", "binary-cache-public-keys"},
    {"trusted-substituters", 'l', "[]", "trusted-binary-caches"}, {"trusted-users", 'l', "", ""},
    {"upgrade-nix-store-path-url", 's', "\"\"", ""}, {"use-case-hack", 'b', "false", ""}, {"use-cgroups", 'b', "false", ""},
    {"use-registries", 'b', "", ""}, {"use-sqlite-wal", 'b', "true", ""}, {"use-xdg-base-directories", 'b', "false", ""},
    {"user-agent-suffix", 's', "\"\"", ""}, {"warn-dirty", 'b', "", ""}, {"warn-large-path-threshold", 'n', "0", ""},
    {"warn-short-path-literals", 'b', "false", ""},
};
static const Setting *findSetting(const Str &name) {
  static const std::map<Str, const Setting *> all = [] {
    std::map<Str, const Setting *> r;
    for (auto &s : settings) {
      r[s.name] = &s;
      for (auto &w : words(s.aliases)) r[w] = &s;
    }
    return r;
  }();
  auto i = all.find(name);
  return i == all.end() ? nullptr : i->second;
}
// "auto" and unset both mean a few parallel builds; each may use all cores (NIX_BUILD_CORES)
static int someJobs() { return (int)std::min(4u, std::max(1u, std::thread::hardware_concurrency())); }
void Config::set(Str k, const Str &v) {
  if (loaded) given.emplace_back(k, v);
  auto flag = [&] {
    if (v == "true" || v == "yes" || v == "1") return true;
    if (v == "false" || v == "no" || v == "0") return false;
    throw Error("Boolean setting '" + k + "' has invalid value '" + v + "'");
  };
  auto num = [&] {
    if (v == "auto") return 0;
    try {
      return std::stoi(v);
    } catch (std::exception &) {
      throw Error("setting '" + k + "' has invalid value '" + v + "'");
    }
  };
  auto count = [&](uint64_t max) -> uint64_t {
    const size_t unit = v.empty() ? Str::npos : Str("KMGT").find((char)toupper((unsigned char)v.back()));
    const Str d = unit == Str::npos ? v : v.substr(0, v.size() - 1);
    const int shift = unit == Str::npos ? 0 : 10 * (int)(unit + 1);
    if (d.empty() || d.size() > 19 || d.find_first_not_of("0123456789") != Str::npos || std::stoull(d) > max >> shift)
      throw Error("setting '" + k + "' has invalid value '" + v + "'");
    return std::stoull(d) << shift;
  };
  bool extra = startsWith(k, "extra-") && k != "extra-platforms";
  if (extra) k = k.substr(6);
  const Setting *known = findSetting(k);
  if (!known) return warnMsg("unknown setting '" + (extra ? "extra-" + k : k) + "'");
  k = known->name;
  auto list = [&](Strs &l) {
    if (!extra) l.clear();
    for (auto &w : words(v)) {
      Str x = w;
      if (&l == &substituters)
        while (x.size() > 1 && x.back() == '/') x.pop_back();
      if (std::find(l.begin(), l.end(), x) == l.end()) l.push_back(x);
    }
  };
  if (k == "substituters") list(substituters);
  else if (k == "trusted-public-keys") list(trustedKeys);
  else if (k == "trusted-users") list(trustedUsers);
  else if (k == "extra-platforms") list(extraPlatforms);
  else if (k == "sandbox-paths") list(sandboxPaths);
  else if (k == "experimental-features") {
    if (!extra) features.clear();
    for (auto &w : words(v)) features.insert(w);
  } else if (k == "system") system = v;
  else if (k == "flake-registry") flakeRegistry = v;
  else if (k == "use-registries") useRegistries = flag();
  else if (k == "netrc-file") {
    if (!v.empty() && v[0] != '/') throw Error("setting 'netrc-file' needs an absolute path, not '" + v + "'");
    netrcFile = v;
  } else if (k == "access-tokens") {
    if (!extra) accessTokens.clear();
    for (auto &w : words(v))
      if (size_t e = w.find('='); e != Str::npos && e && e + 1 < w.size()) accessTokens[w.substr(0, e)] = w.substr(e + 1);
      else warnMsg("ignoring an entry of 'access-tokens' that is not HOST=TOKEN");   // it may be a token: not shown
  }
  else if (k == "max-jobs") maxJobs = v == "auto" ? someJobs() : std::max(0, num());
  else if (k == "builders") builders = v;
  else if (k == "builders-use-substitutes") buildersUseSubstitutes = flag();
  else if (k == "cores") cores = num();
  else if (k == "max-substitution-jobs") downloads = std::max(1, num());
  else if (k == "require-sigs") requireSigs = flag();
  else if (k == "sandbox") sandbox = v == "relaxed" || flag();
  else if (k == "substitute") substitute = flag();
  else if (k == "fallback") fallback = flag();
  else if (k == "keep-going") keepGoing = flag();
  else if (k == "keep-failed") keepFailed = flag();
  else if (k == "timeout") timeout = count(UINT32_MAX);
  else if (k == "max-silent-time") maxSilent = count(UINT32_MAX);
  else if (k == "max-build-log-size") maxLog = count(UINT64_MAX);
  else if (k == "log-lines") logLines = (int)count(100000);
  else if (k == "tarball-ttl") tarballTtl = (int)count(INT32_MAX);
  else if (k == "connect-timeout") connectTimeout = (int)count(86400);
  else if (k == "download-attempts") attempts = std::max(1, (int)count(1000));
  else if (k == "http-connections") connections = (int)count(1000);
  else if (k == "http2") http2 = flag();
  else if (k == "ssl-cert-file") caFile = v;
  else if (k == "keep-outputs") keepOutputs = flag();
  else if (k == "keep-derivations") keepDerivations = flag();
  else if (k == "secret-key-files") list(secretKeys);
  else if (k == "post-build-hook") postBuildHook = v;
  else if (k == "commit-lock-file-summary") commitSummary = v;
  else if (k == "bash-prompt") bashPrompt = v.empty() ? std::nullopt : std::optional<Str>(v);
  else if (k == "bash-prompt-prefix") bashPromptPrefix = v;
  else if (k == "bash-prompt-suffix") bashPromptSuffix = v;
  else if (k == "warn-dirty") warnDirty = flag();
  else if (k == "accept-flake-config") acceptFlakeConfig = flag();
  else if (k == "allow-import-from-derivation") allowIfd = flag();
  else if (k == "pure-eval") pure = flag();
  else if (k == "system-features") {
    if (!extra) systemFeatures.clear();
    for (auto &w : words(v)) systemFeatures.insert(w);
  } else if (k == "show-trace") showTrace = flag();
  else if (k == "nix-path") {
    if (!nixPath || !extra) nixPath = extra ? Strs{channelsProfile} : Strs();
    for (auto &w : words(v)) nixPath->push_back(w);
  } else if (k == "warn-short-path-literals") {
    warnMsg("'warn-short-path-literals' is deprecated, use 'lint-short-path-literals = warn' instead");
    if (flag()) other["lint-short-path-literals"] = "warn";
  } else {
    if (startsWith(k, "lint-") && v != "ignore" && v != "warn" && v != "fatal") throw Error("setting '" + k + "' has invalid value '" + v + "'");
    Json &x = other[k];
    switch (known->kind) {
      case 'b': x = Json(flag()); break;
      case 'n': x = Json((int64_t)count(INT64_MAX)); break;
      case 's': x = Json(v); break;
      case 'l':
        if (!extra || x.kind != Json::Array) x = extra ? Json::parse(known->def) : Json::array();
        for (auto &w : words(v)) x.push(Json(w));
        break;
      default:   // NAME=VALUE ...
        if (!extra || x.kind != Json::Object) x = Json::object();
        for (auto &w : words(v))
          if (size_t e = w.find('='); e != Str::npos) x[w.substr(0, e)] = Json(w.substr(e + 1));
    }
  }
}
static const Json &valueOf(const Config &c, const Str &name) {
  if (auto i = c.other.find(name); i != c.other.end()) return i->second;
  static std::map<Str, Json> defaults;
  static std::mutex mu;
  std::lock_guard<std::mutex> g(mu);
  auto i = defaults.find(name);
  if (i == defaults.end()) i = defaults.emplace(name, Json::parse(findSetting(name)->def)).first;
  return i->second;
}
bool Config::on(const Str &name) const { return valueOf(*this, name).b; }
uint64_t Config::num(const Str &name) const { return (uint64_t)valueOf(*this, name).i; }
Str Config::text(const Str &name) const { return valueOf(*this, name).s; }
Strs Config::items(const Str &name) const {
  Strs r;
  for (auto &x : valueOf(*this, name).a) r.push_back(x.s);
  return r;
}
StrMap Config::pairs(const Str &name) const {
  StrMap r;
  for (auto &[k, x] : valueOf(*this, name).o) r[k] = x.s;
  return r;
}
Strs splitSearchPath(const Str &path) {   // "nixpkgs=flake:nixpkgs:/dir": some colons do not separate
  static const StrSet schemes{"http", "https", "file", "channel", "flake"};
  Strs l;
  for (auto &x : splitStr(path, ':'))
    if (!l.empty() && schemes.count(l.back().substr(l.back().find('=') + 1))) l.back() += ":" + x;
    else l.push_back(x);
  std::erase(l, "");
  return l;
}
bool Config::flag(const Str &a, const std::function<Str(const Str &)> &val) {
  if (!startsWith(a, "--")) return false;
  const Str n = a.substr(2);
  if (n == "relaxed-sandbox") return true;
  if (n == "no-sandbox") return warnMsg("'--no-sandbox' is ignored: nfcxx nix builds in a sandbox only"), true;
  const Setting *s = findSetting(n);
  if (s && n == "sandbox") return true;
  if (s) return set(n, s->kind == 'b' ? "true" : val(a)), true;
  if (startsWith(n, "no-") && (s = findSetting(n.substr(3))) && s->kind == 'b') return set(n.substr(3), "false"), true;
  if (startsWith(n, "extra-") && (s = findSetting(n.substr(6))) && (s->kind == 'l' || s->kind == 'o')) return set(n, val(a)), true;
  return false;
}
Json Config::describe() const {   // for "config show --json"
  static const Config plain;
  Json r = Json::object();
  for (auto &[k, v] : show()) r[k] = Json::object(), r[k]["value"] = v;
  for (auto &[k, v] : plain.show()) r[k]["defaultValue"] = v;
  for (auto &s : settings) {
    if (!r.get(s.name)) continue;
    Json &l = r[s.name]["aliases"] = Json::array();
    for (auto &w : words(s.aliases)) l.push(Json(w));
  }
  return r;
}
std::vector<std::pair<Str, Json>> Config::show() const {
  auto list = [](const auto &l) {
    Json j = Json::array();
    for (auto &x : l) j.push(Json(Str(x)));
    return j;
  };
  Json tokens = Json::object();
  for (auto &[k, v] : accessTokens) tokens[k] = "(hidden)";
  auto n = [](auto x) { return Json((int64_t)x); };
  std::vector<std::pair<Str, Json>> r{{"accept-flake-config", Json(acceptFlakeConfig)}, {"access-tokens", tokens}, {"allow-import-from-derivation", Json(allowIfd)},
          {"bash-prompt", Json(bashPrompt.value_or(""))}, {"bash-prompt-prefix", Json(bashPromptPrefix)}, {"bash-prompt-suffix", Json(bashPromptSuffix)},
          {"builders", Json(builders)}, {"builders-use-substitutes", Json(buildersUseSubstitutes)}, {"commit-lock-file-summary", Json(commitSummary)},
          {"connect-timeout", n(connectTimeout)}, {"cores", n(cores)}, {"download-attempts", n(attempts)}, {"experimental-features", list(features)},
          {"extra-platforms", list(StrSet(extraPlatforms.begin(), extraPlatforms.end()))}, {"fallback", Json(fallback)},
          {"flake-registry", Json(flakeRegistry)}, {"http-connections", n(connections)}, {"http2", Json(http2)}, {"keep-derivations", Json(keepDerivations)}, {"keep-failed", Json(keepFailed)},
          {"keep-going", Json(keepGoing)}, {"keep-outputs", Json(keepOutputs)}, {"log-lines", n(logLines)}, {"max-build-log-size", n(maxLog)},
          {"max-jobs", n(maxJobs)}, {"max-silent-time", n(maxSilent)}, {"max-substitution-jobs", n(downloads)}, {"netrc-file", Json(netrcFile)},
          {"post-build-hook", Json(postBuildHook)}, {"pure-eval", Json(pure)}, {"require-sigs", Json(requireSigs)}, {"sandbox", Json(Str(sandbox ? "true" : "false"))},
          {"sandbox-paths", list(StrSet(sandboxPaths.begin(), sandboxPaths.end()))}, {"secret-key-files", list(secretKeys)}, {"show-trace", Json(showTrace)}, {"ssl-cert-file", Json(caFile)},
          {"substitute", Json(substitute)}, {"substituters", list(substituters)}, {"system", Json(system)}, {"system-features", list(systemFeatures)},
          {"tarball-ttl", n(tarballTtl)}, {"timeout", n(timeout)}, {"trusted-public-keys", list(trustedKeys)}, {"trusted-users", list(trustedUsers)}, {"use-registries", Json(useRegistries)},
          {"warn-dirty", Json(warnDirty)}, {"nix-path", list(nixPath.value_or(Strs()))}};
  StrSet have;
  for (auto &[k, v] : r) have.insert(k);
  for (auto &s : settings)
    if (!have.count(s.name) && Str(s.name) != "warn-short-path-literals") r.push_back({s.name, valueOf(*this, s.name)});
  std::sort(r.begin(), r.end(), [](auto &a, auto &b) { return a.first < b.first; });
  return r;
}
void needFeature(const Str &f, const Str &why) {
  if (!conf.features.count(f)) throw Error("experimental Nix feature '" + f + "' is disabled" + (why.empty() ? "" : " (" + why + ")") +
      "; add '--extra-experimental-features " + f + "' to enable it");
}
// the certificates to trust, unless the setting ssl-cert-file names others
static Str systemCerts() {
  for (auto *v : {"NIX_SSL_CERT_FILE", "SSL_CERT_FILE", "CURL_CA_BUNDLE"})
    if (Str f = getEnv(v); !f.empty()) return f;
  struct stat st;   // of the link itself: one into the host's /nix/store can be followed by the download process only
  for (auto *f : {"/etc/ssl/certs/ca-certificates.crt", "/etc/pki/tls/certs/ca-bundle.crt", "/etc/ssl/ca-bundle.pem", "/etc/ssl/cert.pem",
                  "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem"})
    if (lstat(f, &st) == 0) return f;
  return "";
}
void Config::load() {
  caFile = systemCerts();
  utsname u;
  uname(&u);
  Str m = u.machine;
  system = (m == "arm64" ? "aarch64" : m == "armv8l" ? "armv7l" : m) + "-linux";
  if (m == "x86_64") extraPlatforms = {"i686-linux"};
  if (access("/dev/kvm", R_OK | W_OK) == 0) systemFeatures.insert("kvm");
  cores = 0;
  maxJobs = someJobs();
  std::function<void(const Str &, const Str &, int)> parse = [&](const Str &text, const Str &dir, int depth) {
    for (auto line : splitStr(text, '\n')) {
      line = trim(line.substr(0, line.find('#')));
      auto w = words(line);
      if (w.size() == 2 && (w[0] == "include" || w[0] == "!include") && !dir.empty() && depth < 10) {
        Str f = w[1][0] == '/' ? w[1] : dir + "/" + w[1];
        if (w[0] == "include" || access(f.c_str(), R_OK) == 0) parse(readFile(f), dirName(f), depth + 1);
        continue;
      }
      size_t e = line.find('=');
      if (e != Str::npos) set(trim(line.substr(0, e)), trim(line.substr(e + 1)));
    }
  };
  Str home = getEnv("HOME");
  // a system file written for a daemon may name stores and users this program does not have: what does not apply here is taken and changes nothing
  for (auto &f : {getEnv("NIX_CONF_DIR", "/etc/nix") + "/nix.conf", getEnv("XDG_CONFIG_HOME", home + "/.config") + "/nix/nix.conf"})
    if (access(f.c_str(), R_OK) == 0) parse(readFile(f), dirName(f), 0);
  parse(getEnv("NIX_CONFIG"), "", 0);
  if (getenv("NIX_PATH")) nixPath = splitSearchPath(getEnv("NIX_PATH"));
  if (getenv("NIX_ABORT_ON_WARN")) other["abort-on-warn"] = Json(true);
}
