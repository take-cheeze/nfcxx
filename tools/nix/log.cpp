// What the user sees of messages, builds and copies (docs/notes/nix.md, "Messages"): lines, lines above a status line on a terminal,
// or the JSON events of "--log-format internal-json", which other programs read.
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <chrono>
#include <map>
#include <mutex>

#include "build.hpp"

namespace {
void writeAll(int fd, const Str &s) {
  for (size_t at = 0; at < s.size();) {
    ssize_t n = write(fd, s.data() + at, s.size() - at);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return;
    at += (size_t)n;
  }
}
size_t cut(const Str &s, size_t n) {   // the length of the first N characters of UTF-8
  size_t i = 0;
  while (i < s.size() && (n || ((unsigned char)s[i] & 0xc0) == 0x80))
    if (((unsigned char)s[i++] & 0xc0) != 0x80) n--;
  return i;
}

struct Progress : BuildWatch {
  enum { raw, bar, json } mode = raw;
  int file = -1;   // json-log-path
  std::mutex mu;
  uint64_t last = 0;
  struct Doing {
    Kind kind;
    Str what, text;   // the derivation's name, and the last line of its log
  };
  std::map<uint64_t, Doing> doing;
  uint64_t done[2] = {}, expected[2] = {};
  bool drawn = false;
  std::chrono::steady_clock::time_point at{};

  // --- JSON ---
  void event(Json j) {
    const Str s = j.dump() + "\n";
    if (mode == json) writeAll(2, "@nix " + s);
    if (file >= 0) writeAll(file, s);
  }
  static Json object(const char *action, uint64_t id) {
    Json j = Json::object();
    j["action"] = action;
    if (id) j["id"] = Json((int64_t)id);
    return j;
  }
  void result(uint64_t id, int type, const Json &field) {
    if (mode != json && file < 0) return;
    Json j = object("result", id);
    j["type"] = Json((int64_t)type), j["fields"] = Json::array();
    j["fields"].push(field);
    event(j);
  }

  // --- the status line ---
  void erase() {
    if (drawn) writeAll(2, "\r\x1b[K"), drawn = false;
  }
  void draw(bool now) {
    if (mode != bar) return;
    const size_t transfers = (size_t)std::count_if(doing.begin(), doing.end(), [](auto &x) { return x.second.kind == transfer; });
    if (doing.empty()) return erase();
    const auto t = std::chrono::steady_clock::now();
    if (!now && drawn && t - at < std::chrono::milliseconds(50)) return;
    size_t running = 0;
    for (auto &[id, d] : doing) running += d.kind == build;
    Str s = "[";
    if (const uint64_t all = std::max(expected[1], done[1] + running))
      s += std::to_string(running) + "/" + std::to_string(done[1]) + "/" + std::to_string(all) + " built";
    if (const uint64_t all = std::max(expected[0], done[0] + doing.size() - running - transfers))
      s += Str(s.size() > 1 ? ", " : "") + std::to_string(done[0]) + "/" + std::to_string(all) + " copied";
    const Doing &d = doing.rbegin()->second;
    s = (s.size() > 1 ? s + "] " : "") + d.what + (d.text.empty() ? "" : ": " + d.text);
    winsize w{};
    const size_t width = ioctl(2, TIOCGWINSZ, &w) == 0 && w.ws_col > 1 ? w.ws_col - 1u : 79;
    Str plain;   // a log may hold control characters
    for (size_t i = 0; i < s.size(); i++)
      if (s[i] == '\x1b') {
        if (i + 1 < s.size() && s[i + 1] == '[')
          for (i += 2; i < s.size() && !(s[i] >= '@' && s[i] <= '~');) i++;
      } else plain += (unsigned char)s[i] < 32 || s[i] == 127 ? ' ' : s[i];
    writeAll(2, "\r" + plain.substr(0, cut(plain, width)) + "\x1b[K");
    drawn = true, at = t;
  }

  void message(const Str &m) {
    std::lock_guard<std::mutex> g(mu);
    if (mode == json || file >= 0) {
      Json j = object("msg", 0);
      j["level"] = Json((int64_t)(startsWith(m, "error:") ? 0 : startsWith(m, "warning:") || startsWith(m, "evaluation warning:") ? 1 : 3)), j["msg"] = m;
      event(j);
    }
    if (mode == json) return;
    erase(), writeAll(2, m + "\n"), draw(true);
  }

  // --- builds and copies ---
  uint64_t start(Kind k, const Str &text, const Strs &fields) override {
    if (k == build && (mode == raw || (mode == bar && (conf.printLogs || verbosity > 0)))) message(text + "...");
    std::lock_guard<std::mutex> g(mu);
    const uint64_t id = (uint64_t)getpid() << 32 | ++last;
    Str what = baseName(fields[0]);
    if (endsWith(what, ".drv")) what.resize(what.size() - 4);
    if (k != transfer || mode == bar) doing[id] = {k, k == transfer ? text : what.size() > 33 ? what.substr(33) : what, ""};
    if (mode == json || file >= 0) {
      Json j = object("start", id);
      j["type"] = Json((int64_t)k), j["level"] = Json((int64_t)(k == transfer ? 4 : 3)), j["parent"] = Json((int64_t)0), j["text"] = text, j["fields"] = Json::array();
      for (auto &f : fields) j["fields"].push(Json(f));
      if (k == build) j["fields"].push(Json((int64_t)1)), j["fields"].push(Json((int64_t)1));   // the first round of one
      event(j);
    }
    return draw(k != transfer), id;
  }
  void bytes(uint64_t id, uint64_t n, uint64_t of) override {
    std::lock_guard<std::mutex> g(mu);
    if (mode == json || file >= 0) {
      Json j = object("result", id);
      j["type"] = Json((int64_t)105), j["fields"] = Json::array();
      for (uint64_t x : {n, of, (uint64_t)0, (uint64_t)0}) j["fields"].push(Json(x));
      event(j);
    }
    auto i = doing.find(id);
    if (mode == bar && i != doing.end() && of) i->second.text = std::to_string(100 * std::min(n, of) / of) + "%", draw(false);
  }
  void line(uint64_t id, const Str &text) override {
    std::unique_lock<std::mutex> g(mu);
    result(id, 101, Json(text));
    if (mode == json) return;
    Doing &d = doing[id];
    if (!conf.printLogs) return d.text = text, draw(false);
    erase(), writeAll(2, d.what + "> " + text + "\n"), draw(true);
  }
  void phase(uint64_t id, const Str &name) override {
    std::lock_guard<std::mutex> g(mu);
    result(id, 104, Json(name));
    doing[id].text = "[" + name + "]", draw(false);
  }
  void stop(uint64_t id) override {
    std::lock_guard<std::mutex> g(mu);
    if (auto i = doing.find(id); i != doing.end()) {
      if (i->second.kind != transfer) done[i->second.kind == build]++;
      doing.erase(i);
    }
    if (mode == json || file >= 0) event(object("stop", id));
    draw(true);
  }
  bool shows() const override { return conf.printLogs && mode != json; }
  void expect(Kind k, uint64_t n) override {
    std::lock_guard<std::mutex> g(mu);
    expected[k == build] += n;
  }
};
}  // namespace

void showProgress(const Str &format) {
  static Progress p;
  p.mode = format == "internal-json" ? Progress::json : format == "bar" ? Progress::bar : Progress::raw;
  if (Str f = conf.text("json-log-path"); !f.empty()) {
    p.file = open(f.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0666);
    if (p.file < 0) sysErr("opening '" + f + "'");
  }
  if (p.mode == Progress::raw && p.file < 0) return;
  watch = &p;
  logSink = [](const Str &m) { p.message(m); };
}
