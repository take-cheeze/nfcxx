// Shared pieces of nfcnix (docs/notes/nix.md): errors, files, hashes, JSON, configuration, the host agent and the namespace.
#pragma once
#include <unistd.h>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using Str = std::string;
using Strs = std::vector<Str>;
using StrSet = std::set<Str>;
using StrMap = std::map<Str, Str>;

struct Error : std::runtime_error {
  using std::runtime_error::runtime_error;
};
[[noreturn]] void sysErr(const Str &what);

void logMsg(const Str &m);   // one line on stderr, whole even when several threads log
extern std::function<void(const Str &)> logSink;   // where they go instead (daemon.cpp)
extern bool inChild;   // a process that only evaluates (search.cpp): it shares the parent's connections and must not use them
inline void parentOnly() {
  if (inChild) _exit(1);
}
void warnMsg(const Str &m);
extern int verbosity;

// --- strings ---
Strs splitStr(std::string_view s, char sep);        // keeps empty fields
Strs words(std::string_view s, const char *seps = " \t\n\r");
Str joinStr(const Str &sep, const Strs &v);
Str trim(std::string_view s);
bool startsWith(std::string_view s, std::string_view p);
bool endsWith(std::string_view s, std::string_view p);
Str replaceAll(Str s, const Str &from, const Str &to);
Str shellQuote(const Str &s);
Str printable(const Str &s);   // another's message for this terminal: without its colours and other control characters
Str percentDecode(std::string_view s);
Str percentEncode(std::string_view s, const char *keep = "");
Str getEnv(const char *n, const Str &def = "");

// --- files ---
Str readFile(const Str &path);
void writeFile(const Str &path, std::string_view data, int mode = 0666);
bool exists(const Str &path);   // lstat
bool isDir(const Str &path);
Str readLink(const Str &path);
void mkdirs(const Str &path);
void removeAll(const Str &path);
Str canonPath(std::string_view path);   // lexical: no "." or "..", no trailing slash
Str absPath(const Str &path);
Str baseName(std::string_view path);
Str dirName(std::string_view path);
Strs listDir(const Str &path);          // sorted
struct TmpDir {
  Str path;
  TmpDir();
  ~TmpDir();
};
struct FileLock {   // an advisory lock between processes, held for the object's life
  int fd = -1;
  explicit FileLock(const Str &path);
  ~FileLock();
};
struct PathLock {   // Nix's own lock on a store path, which its daemon takes too: PATH.lock, gone when it is released
  Str path;
  int fd = -1;
  explicit PathLock(const Str &storePath);
  ~PathLock();
  PathLock(const PathLock &) = delete;
};

// --- hashes ---
struct Hash {
  Str algo;    // md5 sha1 sha256 sha512
  Str bytes;
  Str hex() const;
  Str base32() const;
  Str base64() const;
  Str sri() const { return algo + "-" + base64(); }
  bool operator==(const Hash &o) const { return algo == o.algo && bytes == o.bytes; }
};
struct Hasher {
  void *ctx;
  Str algo;
  uint64_t size = 0;
  explicit Hasher(const Str &algo);
  ~Hasher();
  void update(const char *p, size_t n);
  Hash finish();
};
Hash hashString(const Str &algo, std::string_view s);
Hash hashFile(const Str &algo, const Str &path);
Hash parseHash(const Str &s, const Str &algo = "");   // SRI, "algo:hash" or a bare hash with ALGO
Hash parseHashAllowEmpty(const Str &s, const Str &algo);   // an empty hash is the zero hash, with a warning
size_t hashSize(const Str &algo);
Str toHex(std::string_view s);
Str toBase32(std::string_view s);
Str toBase64(std::string_view s);
Str fromBase64(std::string_view s);
bool verifyEd25519(const Str &pub, const Str &sig, const Str &msg);
// Nix's secret keys: the name, ":" and in base-64 the 32 bytes that make the key and its public key
struct SecretKey {
  Str name, seed;
  static SecretKey generate(const Str &name);
  static SecretKey parse(const Str &text);
  Str pub() const;
  Str text() const;
  Str publicText() const;
  Str sign(const Str &msg) const;   // "name:signature"
};

// --- JSON (lock files, registries, output) ---
struct Json {
  enum Kind { Null, Bool, Int, Float, String, Array, Object } kind = Null;
  bool b = false;
  int64_t i = 0;
  double d = 0;
  Str s;
  std::vector<Json> a;
  std::map<Str, Json> o;
  Json() = default;
  Json(bool v) : kind(Bool), b(v) {}
  Json(int v) : kind(Int), i(v) {}
  Json(int64_t v) : kind(Int), i(v) {}
  Json(uint64_t v) : kind(Int), i((int64_t)v) {}
  Json(double v) : kind(Float), d(v) {}
  Json(const Str &v) : kind(String), s(v) {}
  Json(const char *v) : kind(String), s(v) {}
  static Json array() { Json j; j.kind = Array; return j; }
  static Json object() { Json j; j.kind = Object; return j; }
  Json &operator[](const Str &k) { if (kind == Null) kind = Object; return o[k]; }
  const Json *get(const Str &k) const { auto it = o.find(k); return it == o.end() ? nullptr : &it->second; }
  const Str &str(const Str &k) const;         // a string member that must exist
  Str strOr(const Str &k, const Str &def) const;
  void push(Json j) { kind = Array; a.push_back(std::move(j)); }
  Str dump(int indent = -1, int level = 0) const;
  static Json parse(std::string_view s);
  bool operator==(const Json &) const = default;
};
void jsonQuote(Str &out, std::string_view s);
extern int jsonPretty;           // --pretty 1, --no-pretty 0; -1: when the output is a terminal
Str jsonText(const Json &j);     // as a command prints it
Str jsonFloat(double d);

// --- configuration (nix.conf, NIX_CONFIG, --option) ---
struct Config {
  Strs substituters{"https://cache.nixos.org"};
  Strs trustedUsers;   // of the daemon; empty: the user that runs it
  Strs trustedKeys{"cache.nixos.org-1:6NCHdD59X431o0gWypbMrAURkbJ16ZPMQFGspcDShjY="};
  Str system, flakeRegistry = "https://channels.nixos.org/flake-registry.json";
  int maxJobs = 0, cores = 0, downloads = 16;
  bool requireSigs = true, sandbox = true, keepFailed = false, keepGoing = false, printLogs = false, fallback = false, acceptFlakeConfig = false;
  bool offline = false, refresh = false, showTrace = false, pure = true, allowIfd = true, warnDirty = true, substitute = true;
  StrSet systemFeatures{"benchmark", "big-parallel", "nixos-test"};
  Strs extraPlatforms, sandboxPaths;
  StrMap accessTokens;   // HOST[/OWNER[/REPO]] and the secret: never to be shown
  Str netrcFile = "/etc/nix/netrc";
  bool useRegistries = true;
  Str builders = "@/etc/nix/machines";
  bool buildersUseSubstitutes = false;
  uint64_t timeout = 0, maxSilent = 0, maxLog = 0;   // of a build: seconds, seconds and bytes; 0: no limit
  int logLines = 25, tarballTtl = 3600, connectTimeout = 15, attempts = 5, connections = 25;
  bool http2 = true;
  Str caFile;   // ssl-cert-file
  bool keepOutputs = false, keepDerivations = true;   // for the garbage collector
  Strs secretKeys;                                    // files: what is built here is signed with them
  Str postBuildHook, commitSummary;
  std::optional<Str> bashPrompt;
  Str bashPromptPrefix, bashPromptSuffix;
  StrSet features;   // experimental-features: only some change anything here, as flakes are always on
  bool feature(const Str &name) const { return features.count(name) != 0; }
  std::optional<Strs> nixPath;      // $NIX_PATH counts more than nix.conf; without either the channels are used
  Strs include;                     // -I: before that
  std::map<Str, Json> other;        // the rest, by name, when they are set
  bool on(const Str &name) const;   // one of the rest; so are these
  uint64_t num(const Str &name) const;
  Str text(const Str &name) const;
  Strs items(const Str &name) const;
  StrMap pairs(const Str &name) const;
  std::vector<std::pair<Str, Str>> given;   // by flags, for processes that work for this one
  bool loaded = false;
  void set(Str key, const Str &val);
  bool flag(const Str &arg, const std::function<Str(const Str &)> &val);   // "--NAME VALUE", "--NAME", "--no-NAME", "--extra-NAME VALUE"
  void load();
  std::vector<std::pair<Str, Json>> show() const;   // in order; secrets are left out
  Json describe() const;
};
extern Config conf;
Strs splitSearchPath(const Str &path);
void needFeature(const Str &name, const Str &why = "");   // throws when it is not enabled

// --- the host agent and the namespace ---
// nfcnix forks before it enters its namespace. The parent stays outside and runs host programs (git, tar) there on
// request, so they see the host's own /nix and user ids; the child sees the private store at /nix.
extern Str storeRoot;       // the host directory that holds nix/store and nix/var
extern bool hostHasStore;   // the host has a populated /nix/store of its own
Str hostPath(const Str &p);   // a path as host programs see it: /nix/... is under storeRoot
void enterNamespace(int argc, char **argv);   // returns in the child only
int hostTerminal(const Strs &argv);   // with this process's own input and output; its exit code
extern Str startDir;   // where the command was started, when this process is elsewhere
[[noreturn]] void execInStore(const Strs &argv, const StrMap &env);   // the last step of run, shell and develop
void showHostStore();   // in a forked child that runs a host program inside the namespace: the host's store under ours
struct RunResult {
  int status = 0;
  Str out, err;
};
struct RunOpts {
  Str cwd;
  StrMap env;            // added to the environment
  Str input;
  Str stdoutFile;        // written there instead of RunResult::out
  bool inheritErr = false;
};
RunResult hostTry(const Strs &argv, const RunOpts &o = {});
Str hostRun(const Strs &argv, const RunOpts &o = {});   // throws when the program fails
// starts ARGV on the host with its stdout on a pipe; wait() gives its status
struct HostPipe {
  int fd = -1, statusFd = -1;
  explicit HostPipe(const Strs &argv, int stdinFd = -1, int errFd = 2);
  int wait();
  ~HostPipe();
};
void setMaps(int uid, int gid, int inUid, int inGid);

void parallelFor(size_t n, int threads, const std::function<void(size_t)> &f);   // rethrows the first error
