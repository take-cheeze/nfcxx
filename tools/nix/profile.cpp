#include "profile.hpp"

#include <sys/stat.h>

#include <algorithm>
#include <climits>

#include "helper.hpp"

static const Str currentLink = "/nix/var/nix/current-profile", mark = "# Written by \"nfcxx nix profile\", which also removes it.\n";

static Str inside(const Str &p) {   // the namespace's name for a path of the store's directory
  return startsWith(p, storeRoot + "/nix/") ? p.substr(storeRoot.size()) : p;
}
static bool isLink(const Str &p) {
  struct stat st;
  return lstat(p.c_str(), &st) == 0 && S_ISLNK(st.st_mode);
}
Str followToStore(Str p) {
  p = inside(absPath(p));
  for (int n = 0; n < 40; n++) {
    if (inStore(p)) return toStorePath(p);
    if (!isLink(p)) return "";
    Str t = readLink(p);
    p = inside(canonPath(t[0] == '/' ? t : dirName(p) + "/" + t));
  }
  return "";
}

Profile::Profile(const Str &at) : path(at.empty() ? isLink(currentLink) ? readLink(currentLink) : profilesDir + "/profile" : inside(absPath(at))) {
  if (inStore(path)) throw Error("the profile '" + path + "' cannot be in the store");
}
void useProfile(const Str &path) {
  const Str tmp = currentLink + ".tmp-" + std::to_string(getpid()), to = Profile(path).path;
  unlink(tmp.c_str());
  if (symlink(to.c_str(), tmp.c_str()) < 0 || rename(tmp.c_str(), currentLink.c_str()) < 0) sysErr("creating symlink '" + currentLink + "'");
  Profile().writeCommands();
}
static int linkNumber(const Str &name, const Str &profile) {   // NAME is PROFILE-N-link
  if (!startsWith(name, profile + "-") || !endsWith(name, "-link") || name.size() < profile.size() + 7) return 0;
  const Str n = name.substr(profile.size() + 1, name.size() - profile.size() - 6);
  return n.size() > 9 || n[0] == '0' || n.find_first_not_of("0123456789") != Str::npos ? 0 : std::stoi(n);
}
int Profile::current() const { return isLink(path) ? linkNumber(baseName(readLink(path)), baseName(path)) : 0; }
std::vector<Generation> Profile::generations() const {
  std::vector<Generation> r;
  const Str dir = dirName(path), name = baseName(path);
  if (!isDir(dir + "/.")) return r;
  for (auto &f : listDir(dir))
    if (int n = linkNumber(f, name); n && isLink(dir + "/" + f)) {
      struct stat st;
      if (lstat((dir + "/" + f).c_str(), &st) == 0) r.push_back({n, dir + "/" + f, st.st_mtime});
    }
  std::sort(r.begin(), r.end(), [](auto &a, auto &b) { return a.number < b.number; });
  return r;
}
Str Profile::target() const { return isLink(path) ? followToStore(path) : ""; }

void Profile::switchTo(int number) {
  const Str tmp = path + ".tmp-" + std::to_string(getpid());
  unlink(tmp.c_str());
  if (symlink((baseName(path) + "-" + std::to_string(number) + "-link").c_str(), tmp.c_str()) < 0 || rename(tmp.c_str(), path.c_str()) < 0)
    sysErr("creating symlink '" + path + "'");
  writeCommands();
}
void addToProfile(const Str &at, const Str &path) {
  Profile p(at);
  PathLock lock(p.path);
  p.add(path);
}
void Profile::add(const Str &storePath) {
  if (exists(path) && !isLink(path)) throw Error("the profile '" + path + "' is not a symbolic link");
  auto all = generations();
  if (!all.empty() && followToStore(all.back().link) == storePath) return switchTo(all.back().number);
  const int n = all.empty() ? 1 : all.back().number + 1;
  const Str link = path + "-" + std::to_string(n) + "-link";
  if (!startsWith(path, "/nix/")) store.addRoot(link, storePath);
  else if (symlink(storePath.c_str(), link.c_str()) < 0) sysErr("creating symlink '" + link + "'");
  switchTo(n);
}
void Profile::list() const {
  const int now = current();
  for (auto &g : generations()) {
    char b[32];
    strftime(b, sizeof b, "%Y-%m-%d %H:%M:%S", localtime(&g.time));
    printf("%4d   %s   %s\n", g.number, b, g.number == now ? "(current)" : "");
  }
}
void Profile::rollback(std::optional<int> to, bool dryRun) {
  const int now = current();
  auto all = generations();
  if (!to) {
    for (auto &g : all)
      if (g.number < now) to = g.number;
    if (!to) throw Error("no profile version older than the current (" + std::to_string(now) + ") exists");
  } else if (std::none_of(all.begin(), all.end(), [&](auto &g) { return g.number == *to; }))
    throw Error("profile version " + std::to_string(*to) + " does not exist");
  logMsg("switching profile from version " + std::to_string(now) + " to " + std::to_string(*to));
  if (!dryRun) switchTo(*to);
}
void Profile::removeSome(const std::function<bool(const Generation &)> &which, bool dryRun, bool newestFirst) {
  auto all = generations();
  if (newestFirst) std::reverse(all.begin(), all.end());
  for (auto &g : all) {
    if (!which(g)) continue;
    logMsg((dryRun ? "would remove" : "removing") + Str(" profile version ") + std::to_string(g.number));
    if (!dryRun && unlink(g.link.c_str()) < 0) sysErr("deleting '" + g.link + "'");
  }
}
void Profile::remove(const Strs &spec, bool dryRun) {
  if (spec.empty()) return;
  const int now = current();
  auto digits = [](const Str &s) { return !s.empty() && s.size() < 10 && s.find_first_not_of("0123456789") == Str::npos; };
  const Str &one = spec[0];
  if (spec.size() == 1 && one == "old") return removeSome([&](auto &g) { return g.number != now; }, dryRun);
  if (spec.size() == 1 && one[0] == '+') {
    int keep = digits(one.substr(1)) ? std::stoi(one.substr(1)) : 0;
    if (!keep) throw Error("invalid number of generations '" + one + "'");
    auto all = generations();   // the current one and those before it count
    int least = 0;
    for (auto g = all.rbegin(); g != all.rend() && keep; g++)
      if (g->number <= now) least = g->number, keep--;
    return removeSome([&](auto &g) { return g.number < least; }, dryRun, true);
  }
  if (spec.size() == 1 && endsWith(one, "d")) {
    const Str n = one.substr(0, one.size() - 1);
    if (!digits(n) || n.size() > 6 || !std::stoi(n)) throw Error("invalid number of days specifier '" + one + "', expected something like '14d'");
    const time_t limit = time(nullptr) - (time_t)std::stoi(n) * 86400;
    bool older = false;   // the newest from before the limit was still in use after it
    return removeSome([&](auto &g) {
      if (older) return g.number != now;
      older = g.time < limit;
      return false;
    }, dryRun, true);
  }
  std::set<int> which;
  for (auto &s : spec) {
    if (!digits(s)) throw Error("invalid generation number '" + s + "'");
    which.insert(std::stoi(s));
  }
  if (which.count(now)) throw Error("cannot delete current version of profile '" + path + "'");
  removeSome([&](auto &g) { return which.count(g.number) != 0; }, dryRun);
}

// --- the scripts ---
Str Profile::commandsDir() const { return path == Profile().path ? storeRoot + "/bin" : hostPath(path) + "-bin"; }
void Profile::writeCommands() const {
  StrMap want;
  if (const Str bin = path + "/bin"; current() && isDir(bin + "/."))
    for (auto &n : listDir(bin)) {
      const Str f = bin + "/" + n;
      struct stat st;
      if (stat(f.c_str(), &st) < 0 || !S_ISREG(st.st_mode) || !(st.st_mode & 0111)) continue;
      want[n] = "#!/bin/sh\n" + mark + "exec " + shellQuote(toolPath) + " --store " + shellQuote(storeRoot) + " enter -- " + shellQuote(f) + " \"$@\"\n";
    }
  // every profile but the store's own keeps a directory beside it, also while STORE/bin is for its commands
  Strs dirs;
  if (path == Profile().path) dirs.push_back(storeRoot + "/bin");
  if (path != profilesDir + "/profile") dirs.push_back(path + "-bin");
  for (auto &dir : dirs) {
    if (want.empty() && !isDir(dir)) continue;
    mkdirs(dir);
    auto left = want;
    for (auto &n : listDir(dir)) {
      const Str f = dir + "/" + n;
      struct stat st;
      const bool file = lstat(f.c_str(), &st) == 0 && S_ISREG(st.st_mode);
      if (const Str old = file ? readFile(f) : ""; old.find(mark) == Str::npos) {
        if (left.erase(n)) warnMsg("'" + hostPath(f) + "' is not a file of 'nfcxx nix profile'; it is left as it is");
      } else if (!left.count(n)) unlink(f.c_str());
      else if (left[n] == old) left.erase(n);
    }
    for (auto &[n, text] : left) {
      const Str tmp = dir + "/.tmp-" + std::to_string(getpid());
      writeFile(tmp, text);
      if (chmod(tmp.c_str(), 0755) < 0 || rename(tmp.c_str(), (dir + "/" + n).c_str()) < 0) sysErr("writing '" + dir + "/" + n + "'");
    }
  }
}
void Profile::adviseCommands() const {
  const Str dir = commandsDir();
  if (!isDir(dir) || listDir(dir).empty()) return;
  for (auto &p : splitStr(getEnv("PATH"), ':'))
    if (p == dir) return;
  logMsg("the commands of the profile are in '" + dir + "'; to have them on your PATH, add this to your shell's start file:\n  export PATH=" +
         shellQuote(dir) + ":$PATH");
}

std::vector<Profile> allProfiles() {
  StrSet found;
  auto look = [&](const Str &link) {   // LINK may be a generation
    if (!endsWith(link, "-link")) return;
    const Str s = link.substr(0, link.size() - 5);
    const size_t e = s.rfind('-');
    if (e == Str::npos || e < s.rfind('/') + 2) return;
    if (const Str p = s.substr(0, e); linkNumber(baseName(link), baseName(p)) && Profile(p).current()) found.insert(p);
  };
  std::function<void(const Str &)> walk = [&](const Str &dir) {
    for (auto &n : listDir(dir))
      if (const Str p = dir + "/" + n; isLink(p)) look(p);
      else if (isDir(p)) walk(p);
  };
  if (isDir(profilesDir)) walk(profilesDir);
  const Str aut = "/nix/var/nix/gcroots/auto";
  if (isDir(aut))
    for (auto &n : listDir(aut))
      if (isLink(aut + "/" + n)) look(readLink(aut + "/" + n));
  std::vector<Profile> r;
  for (auto &p : found) r.emplace_back(p);
  return r;
}
