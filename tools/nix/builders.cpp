// Remote builders (docs/notes/nix.md, "Remote builders"): the setting "builders", the choice of a machine for a derivation, and a build
// there by the protocols of remote.cpp. Which machine gets it, and when it is built here, is as in Nix.
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <deque>
#include <mutex>

#include "build.hpp"
#include "remote.hpp"
#include "storecmd.hpp"

namespace {
struct Machine {
  Str uri, name;
  StrSet systems, features, mandatory;
  size_t jobs = 1;
  double speed = 1;
  bool gone = false;   // could not be reached
};
void parseMachines(const Str &text, std::vector<Machine> &r, int depth = 0) {
  for (auto &line : splitStr(replaceAll(text, ";", "\n"), '\n')) {
    auto f = words(line.substr(0, line.find('#')));
    if (f.empty()) continue;
    if (f[0][0] == '@') {   // a file, which need not be there
      Str file = f[0].substr(1);
      if (f.size() > 1 || file.empty() || file[0] != '/' || depth > 10)
        throw Error("bad entry '" + trim(line) + "' in 'builders': '@' needs an absolute path");
      if (exists(file)) parseMachines(readFile(file), r, depth + 1);
      continue;
    }
    auto bad = [&](const Str &why) { return Error("bad machine '" + trim(line) + "' in 'builders': " + why); };
    if (f.size() > 8) throw bad("it has more than 8 fields");
    f.resize(8, "-");
    auto set = [&](size_t i) {
      StrSet s;
      if (f[i] != "-")
        for (auto &x : splitStr(f[i], ','))
          if (!x.empty()) s.insert(x);
      return s;
    };
    Machine m;
    if (f[0][0] == '/' || StrSet{"auto", "daemon", "local"}.count(f[0].substr(0, f[0].find('?'))))
      throw bad("only ssh:// and ssh-ng:// are supported");
    m.uri = f[0].find("://") == Str::npos ? "ssh://" + f[0] : f[0];
    if (!isRemoteUri(m.uri)) throw bad("only ssh:// and ssh-ng:// are supported");
    m.name = parseStoreUri(m.uri).base;
    auto param = [&](size_t i, const char *k) {
      if (f[i] != "-") m.uri += (m.uri.find('?') == Str::npos ? "?" : "&") + Str(k) + "=" + percentEncode(f[i], "/");
    };
    param(2, "ssh-key"), param(7, "base64-ssh-public-host-key");
    m.systems = set(1);
    if (m.systems.empty()) m.systems = {conf.system};
    try {
      size_t end = 0;
      if (f[3] != "-") {
        if (f[3].find_first_not_of("0123456789") != Str::npos) throw std::invalid_argument("");
        m.jobs = std::stoul(f[3]);
      }
      if (f[4] != "-" && (m.speed = std::stod(f[4], &end), end != f[4].size() || !(m.speed >= 0))) throw std::invalid_argument("");
    } catch (std::exception &) {
      throw bad("the fields 4 (jobs) and 5 (speed factor) are numbers");
    }
    m.mandatory = set(6), m.features = set(5);
    m.features.insert(m.mandatory.begin(), m.mandatory.end());
    r.push_back(m);
  }
}
std::vector<Machine> &machines() {
  static std::vector<Machine> l = [] {
    std::vector<Machine> r;
    parseMachines(conf.builders, r);
    return r;
  }();
  return l;
}
std::mutex mu;

// the builds of all processes on this store count: each has a lock on one of the machine's files
Str slotFile(const Machine &m, const Str &end) {
  Str n = replaceAll(m.name, "/", "_");
  if (n.size() > 200) n = hashString("sha256", n).base32();
  return "/nix/var/nix/current-load/" + n + end;
}
std::shared_ptr<void> tryLock(const Str &file) {
  int fd = open(file.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
  if (fd < 0) sysErr("opening '" + file + "'");
  if (flock(fd, LOCK_EX | LOCK_NB) < 0) return close(fd), nullptr;
  return {&machines(), [fd](void *) { flock(fd, LOCK_UN), close(fd); }};   // unlocked: a build's process can have the descriptor too
}

struct Log {   // the build's output: kept as that of a local build, printed with -L
  std::mutex mu;
  int fd;
  Str name;
  std::deque<Str> last;
  Watched seen;
  Log(const Str &drv, const Str &n, const Str &machine) : name(n), seen(BuildWatch::build, "building '" + drv + "' on '" + machine + "'", {drv, machine}) {
    Str f = buildLogFile(drv);
    mkdirs(dirName(f));
    fd = open(f.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  }
  ~Log() {
    if (fd >= 0) close(fd);
  }
  void line(const Str &l) {
    std::lock_guard<std::mutex> g(mu);
    Str t = l + "\n";
    if (fd >= 0 && write(fd, t.data(), t.size()) < 0) {}
    if (startsWith(l, "@nix ")) return;
    if (watch) watch->line(seen.id, l);
    else if (conf.printLogs) logMsg(name + "> " + l);
    last.push_back(l);
    if (last.size() > 25) last.pop_front();
  }
};
}  // namespace

bool BuildNeeds::local() const {
  if (builtin) return true;
  if (system != conf.system && std::find(conf.extraPlatforms.begin(), conf.extraPlatforms.end(), system) == conf.extraPlatforms.end()) return false;
  return std::all_of(features.begin(), features.end(), [](auto &f) { return conf.systemFeatures.count(f) || (f == "ca-derivations" && conf.features.count(f)); });
}
size_t builderSlots() {
  size_t n = 0;
  for (auto &m : machines()) n += m.jobs;
  return n;
}
std::optional<BuildPlace> placeFor(const Str &drv, const BuildNeeds &n, size_t running) {
  std::lock_guard<std::mutex> g(mu);
  const bool can = n.local(), now = running < (size_t)std::max(conf.maxJobs, n.builtin ? 1 : 0);
  auto here = [&]() -> std::optional<BuildPlace> {
    if (now) return BuildPlace{};
    return {};
  };
  if (n.builtin || (n.preferLocal && can && conf.maxJobs)) return here();
  auto &l = machines();
  BuildPlace best;
  size_t bestLoad = 0;
  bool right = false, any = false;
  for (size_t i = 0; i < l.size(); i++) {
    auto &m = l[i];
    any |= !m.gone;
    if (m.gone || !m.systems.count(n.system)) continue;
    if (!std::all_of(n.features.begin(), n.features.end(), [&](auto &f) { return m.features.count(f); })) continue;
    if (!std::all_of(m.mandatory.begin(), m.mandatory.end(), [&](auto &f) { return std::count(n.features.begin(), n.features.end(), f); })) continue;
    if (!m.jobs) continue;
    right = true;
    mkdirs("/nix/var/nix/current-load");
    std::shared_ptr<void> slot;
    size_t load = 0;
    for (size_t s = 0; s < m.jobs; s++) {
      auto k = tryLock(slotFile(m, "-" + std::to_string(s)));
      if (!k) load++;
      else if (!slot) slot = k;
    }
    if (!slot) continue;
    // the least load for its speed; then the fastest; then the least load
    bool better = best.machine < 0;
    if (!better) {
      auto &b = l[(size_t)best.machine];
      double x = (double)load * b.speed, y = (double)bestLoad * m.speed;
      better = x < y || (x == y && (m.speed > b.speed || (m.speed == b.speed && load < bestLoad)));
    }
    if (better) best = {(int)i, slot}, bestLoad = load;
  }
  if (best.machine >= 0) return best;
  if (can && conf.maxJobs) return here();
  if (right) return {};
  Str what = "a '" + n.system + "'" + (n.features.empty() ? "" : " with the system features '" + joinStr(" ", n.features) + "'");
  if (can) throw Error("cannot build '" + drv + "': 'max-jobs' is 0, and no machine in 'builders' is " + what);
  if (!l.empty()) throw Error(what + " is required to build '" + drv + "', but I am a '" + conf.system +
      "', and no machine in 'builders' " + (any ? "is one" : "can be reached"));
  return BuildPlace{};   // the build itself says what is missing
}

bool buildRemotely(const Str &drv, const BuildPlace &p) {
  Machine m;
  {
    std::lock_guard<std::mutex> g(mu);
    m = machines()[(size_t)p.machine];
  }
  Derivation d = store.readDrv(drv);
  std::vector<std::unique_ptr<PathLock>> locks;
  StrSet outs, inputs = d.inputSrcs;
  const bool floating = d.floating();   // only the build shows what its outputs are
  for (auto &[k, o] : d.outputs) outs.insert(floating ? drv + "." + k : o.path);
  for (auto &o : outs) locks.push_back(std::make_unique<PathLock>(o));
  if (std::all_of(d.outputs.begin(), d.outputs.end(), [&](auto &o) {
        auto p = store.outputPath(drv, o.first);
        return p && store.valid(*p);
      })) return true;
  for (auto &[k, os] : d.inputDrvs)
    for (auto &o : os) inputs.insert(store.builtPath(k, o));
  inputs = store.closure(inputs);

  Log log(drv, d.name, m.name);
  std::unique_ptr<RemoteStore> r;
  try {
    r = connectRemote(m.uri, [&](const Str &l) { log.line(l); });
    r->noSigs = true;   // as in Nix: inputs that were built here have none
  } catch (Error &e) {
    std::lock_guard<std::mutex> g(mu);
    auto &x = machines()[(size_t)p.machine];
    Str said = log.last.empty() ? "" : " (" + log.last.back() + ")";
    if (!x.gone) warnMsg(Str(e.what()) + said + "; it gets no builds");
    return x.gone = true, false;
  }
  if (!watch) logMsg("building '" + drv + "' on '" + m.name + "'...");
  auto fail = [&](const Str &e) {
    Str t = "build of '" + drv + "' on '" + m.name + "' failed: " + e;
    std::lock_guard<std::mutex> g(log.mu);
    if ((!conf.printLogs || watch) && !log.last.empty() && e.find("log lines:") == Str::npos) {
      t += ";\n       last " + std::to_string(log.last.size()) + " log lines:";
      for (auto &l : log.last) t += "\n       > " + l;
      t += "\n       For full logs, run:\n         nfcxx nix log " + drv;
    }
    return Error(t);
  };
  try {
    {   // two builds do not send the same inputs at once
      FileLock up(slotFile(m, ".upload-lock"));
      StrSet have = r->have(inputs, conf.buildersUseSubstitutes);
      StrSet send;
      for (auto &i : inputs)
        if (!have.count(i)) send.insert(i);
      if (!send.empty()) logMsg("copying " + std::to_string(send.size()) + " paths to '" + m.name + "'...");
      for (auto &i : inOrder(send)) {
        if (verbosity) logMsg("copying path '" + i + "' to '" + m.name + "'...");
        r->put(*store.query(i), [&](const Sink &s) { narDump(i, s); });
      }
    }
    d.inputDrvs.clear(), d.inputSrcs = inputs;
    BuildReply b = r->build(drv, d);
    if (!b.ok()) throw Error(b.error);
    if (floating) {
      outs.clear();
      for (auto &[k, o] : d.outputs) {
        auto x = b.outputs.find(k);
        if (x == b.outputs.end()) throw Error("it does not say what the output '" + k + "' is");
        if (storeName(x->second.path) != outputName(d.name, k)) throw Error("'" + x->second.path + "' is not a name for the output '" + k + "'");
        outs.insert(o.path = x->second.path);
      }
    }
    // the outputs. A machine that the user has named as a builder is trusted to have built them, as in Nix; what can be checked is
    auto infos = r->infos(outs, false);
    StrSet left = outs;
    while (!left.empty()) {
      size_t before = left.size();
      for (auto &[k, o] : d.outputs) {
        if (!left.count(o.path)) continue;
        if (!infos.count(o.path)) throw Error("it does not have the output '" + o.path + "'");
        PathInfo i = infos[o.path];
        bool wait = false;
        for (auto &x : i.refs) {
          if (!inputs.count(x) && !outs.count(x)) throw Error("the output '" + o.path + "' refers to '" + x + "', which is no input of it");
          wait |= x != o.path && left.count(x);
        }
        if (wait) continue;
        i.deriver = drv, i.ultimate = false;
        if (!floating) i.ca = "";
        else if (!i.contentAddressed() || !startsWith(i.ca, caText(o.method(), {o.algo(), ""})))
          throw Error("the output '" + o.path + "' is not named by its contents as the derivation wants it");
        if (d.fixed()) {
          bool rec = startsWith(o.hashAlgo, "r:");
          i.ca = "fixed:" + Str(rec ? "r:" : "") + parseHash(o.hash, rec ? o.hashAlgo.substr(2) : o.hashAlgo).algo + ":" +
                 parseHash(o.hash, rec ? o.hashAlgo.substr(2) : o.hashAlgo).base32();
          if (!i.refs.empty() || !i.contentAddressed()) throw Error("the output '" + o.path + "' is not what its hash says");
        }
        if (!store.valid(o.path)) {
          logMsg("copying path '" + o.path + "' from '" + m.name + "'...");
          r->get(i, [&](const Source &s) { receivePath(i, s, !floating); });
        }
        left.erase(o.path);
      }
      if (left.size() == before) throw Error("its outputs refer to each other in a circle");
    }
    for (auto &[k, o] : d.outputs)
      if (d.impure()) store.noteImpure(drv, k, o.path);
      else if (floating) store.addRealisation({store.realisationId(drv, k), k, o.path, {}});
  } catch (Error &e) {
    r.reset();   // the last lines
    throw fail(e.what());
  }
  return true;
}
