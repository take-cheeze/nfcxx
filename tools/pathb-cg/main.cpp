// pathb-cg: takes the place of the qbe command (docs/notes/pathb-cg.md). It reads the same IL and writes the same kind of
// assembly text. The functions that it does not compile go to QBE, whose text comes first.
//
//   pathb-cg --qbe=PATH [QBE's options] [-o FILE] {FILE, -}
//
// With a target that it does not have, or an option that changes code in ways it does not know, QBE gets everything. Where there is no
// QBE at PATH, a function that it does not compile is an error with its name and the reason. Without -t: the host's target, as QBE.
//   NFCXX_PATHB_CG=strict       a function that fails (which is not one that is refused) is an error, not QBE's
//   NFCXX_PATHB_CG=stats        a line for each refused function on the standard error output, and the counts
#include <fcntl.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>

#include <csignal>
#include <cstdio>
#include <cstdlib>

#include "ir.h"

using namespace cg;

namespace {

bool readall(int fd, std::string &s) {
  char buf[1 << 16];
  for (;;) {
    ssize_t n = read(fd, buf, sizeof buf);
    if (n < 0) return false;
    if (n == 0) return true;
    s.append(buf, (size_t)n);
  }
}
bool writeall(int fd, const std::string &s) {
  for (size_t i = 0; i < s.size();) {
    ssize_t n = write(fd, s.data() + i, s.size() - i);
    if (n <= 0) return false;
    i += (size_t)n;
  }
  return true;
}

// QBE's name for this host, and what -t? prints.
const char *host_target() {
#if defined __APPLE__ && defined __aarch64__
  return "arm64_apple";
#elif defined __APPLE__
  return "amd64_apple";
#elif defined __aarch64__
  return "arm64";
#elif defined __riscv
  return "rv64";
#else
  return "amd64_sysv";
#endif
}

// Runs QBE on IN; its status.
int qbe(const std::string &path, const std::vector<std::string> &args, const std::string &in, std::string &out) {
  int p[2], q[2];
  if (pipe(p) || pipe(q)) return 127;
  pid_t pid = fork();
  if (pid < 0) return 127;
  if (pid == 0) {
    dup2(p[0], 0);
    dup2(q[1], 1);
    for (int fd : {p[0], p[1], q[0], q[1]}) close(fd);
    std::vector<char *> av{const_cast<char *>(path.c_str())};
    for (const std::string &a : args) av.push_back(const_cast<char *>(a.c_str()));
    av.push_back(const_cast<char *>("-"));
    av.push_back(nullptr);
    execv(path.c_str(), av.data());
    fprintf(stderr, "pathb-cg: cannot run %s\n", path.c_str());
    _exit(127);
  }
  close(p[0]);
  close(q[1]);
  fcntl(p[1], F_SETFL, O_NONBLOCK);
  size_t at = 0;
  char buf[1 << 16];
  for (bool open = true; open;) {
    pollfd fds[2] = {{q[0], POLLIN, 0}, {p[1], POLLOUT, 0}};
    if (poll(fds, p[1] >= 0 ? 2 : 1, -1) < 0) break;
    if (p[1] >= 0 && fds[1].revents) {
      ssize_t n = write(p[1], in.data() + at, in.size() - at);
      if (n > 0) at += (size_t)n;
      if (n < 0 || at == in.size()) close(p[1]), p[1] = -1;
    }
    if (fds[0].revents) {
      ssize_t n = read(q[0], buf, sizeof buf);
      if (n <= 0) open = false;
      else out.append(buf, (size_t)n);
    }
  }
  if (p[1] >= 0) close(p[1]);
  close(q[0]);
  int st;
  if (waitpid(pid, &st, 0) < 0) return 127;
  return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

// The source files (dbgfile), numbered as QBE does: in the order in which they come, each once.
struct Files {
  std::vector<std::string> name;
  int cur = 0;
  void read(std::string_view s) {
    for (size_t i = 0; i < s.size();) {
      size_t e = s.find('\n', i);
      if (e == s.npos) e = s.size();
      if (s.substr(i, 8) == "dbgfile ") {
        std::string l(s.substr(i + 8, e - i - 8));
        for (cur = 0; cur < (int)name.size() && name[cur] != l;) cur++;
        if (cur++ == (int)name.size()) name.push_back(l);
      }
      i = e + 1;
    }
  }
};

// The types and source files of S, which the functions behind them name, without the data.
void types(std::string_view s, std::string &out) {
  for (size_t i = 0; i < s.size();) {
    size_t e = s.find('\n', i);
    if (e == s.npos) e = s.size();
    if (s.substr(i, 5) == "type ") {
      int depth = 0;
      for (e = i; e < s.size() && !(s[e] == '}' && --depth == 0);) depth += s[e++] == '{';
      while (e < s.size() && s[e] != '\n') e++;
    }
    if (s.substr(i, 5) == "type " || s.substr(i, 8) == "dbgfile ") out.append(s.substr(i, e - i)), out += '\n';
    i = e + 1;
  }
}

}  // namespace

int main(int argc, char **argv) {
  signal(SIGPIPE, SIG_IGN);
  std::string path = "qbe", outfile = "-";
  std::vector<std::string> args, files;
  Module m;
  bool whole = false, other = false, code16 = false;
  auto target = [&](const std::string &t) {
    m.opt.apple = t == "arm64_apple";
    m.opt.arch = t == "arm64" || m.opt.apple ? A64 : t == "rv64" ? R64 : t.compare(0, 4, "csky") == 0 ? CK : X64;
    m.opt.win = t == "amd64_win";
    m.opt.regparm = t == "i386_regparm3";
    m.opt.ia32 = t == "i386" || m.opt.regparm;
    m.opt.hardfp = t == "csky_fpu";
    m.opt.csky = t == "csky" || m.opt.hardfp;
    other = !m.opt.csky && t != "amd64_sysv" && !m.opt.win && !m.opt.ia32 && t != "arm64" && t != "rv64" && !m.opt.apple;
  };
  target(host_target());
  for (int i = 1; i < argc; i++) {
    std::string a = argv[i];
    if (a.compare(0, 6, "--qbe=") == 0) path = a.substr(6);
    else if (a == "-o" && i + 1 < argc) outfile = argv[++i];
    else if (a.compare(0, 2, "-t") == 0 && (a.size() > 2 || i + 1 < argc)) {
      std::string t = a.size() > 2 ? a.substr(2) : argv[++i];
      if (t == "?") return puts(host_target()), 0;
      target(t);
      args.push_back("-t");
      args.push_back(t);
    } else if (a == "-U" || a == "-p" || a == "-V" || a == "-F" || a == "-Y" || a == "-R" || a == "-C") {
      if (a == "-U") m.opt.unwind = false;
      if (a == "-p") m.opt.pic = true;
      if (a == "-V") m.opt.vec = true;
      if (a == "-F") m.opt.assoc = true;
      args.push_back(a);
    } else if (a == "-" || a[0] != '-')
      files.push_back(a);
    else {
      args.push_back(a);
      if (a == "-n") m.opt.nofp = true;
      else if (a == "-A") m.opt.abs = true;
      else if (a == "-S") m.opt.nosib = true;
      else if (a == "-m16") code16 = true;   // (real mode: gas adds the size prefixes)
      else if (a == "-N") m.opt.faults = true;
      else if (a == "-G" && i + 1 < argc) {
        args.push_back(argv[++i]);
        m.opt.guard = args.back() == "all" ? 2 : 1;
      } else whole = true;
    }
  }
  m.opt.code16 = code16;
  whole = whole || other || (code16 && !m.opt.ia32);
  if (m.opt.arch != X64) m.opt.vec = m.opt.abs = false;
  if (m.opt.apple || m.opt.win) m.opt.guard = 0, m.opt.pic = false;   // (as QBE: no guard; what is elsewhere says so itself)
  if (m.opt.csky) m.opt.guard = 0, m.opt.pic = m.opt.assoc = false, m.opt.nosib = true, m.opt.nofp = false;   // (as QBE's)
  if (m.opt.ia32) m.opt.guard = 0, m.opt.pic = m.opt.vec = m.opt.unwind = false, m.opt.nofp = m.opt.abs = true;   // (as QBE's code)
  std::string env = getenv("NFCXX_PATHB_CG") ? getenv("NFCXX_PATHB_CG") : "";
  bool strict = env.find("strict") != env.npos, stats = env.find("stats") != env.npos;
  std::string only = getenv("NFCXX_PATHB_CG_ONLY") ? getenv("NFCXX_PATHB_CG_ONLY") : "";   // (for a search: from, to)
  long from = 0, to = -1;
  if (!only.empty()) sscanf(only.c_str(), "%ld,%ld", &from, &to);
  std::string in;
  if (files.empty()) files.push_back("-");
  for (const std::string &f : files) {
    int fd = f == "-" ? 0 : open(f.c_str(), O_RDONLY);
    if (fd < 0 || !readall(fd, in)) return fprintf(stderr, "pathb-cg: cannot read '%s'\n", f.c_str()), 1;
    if (fd) close(fd);
  }

  std::string why;                     // (the first function that is QBE's, and why)
  std::string rest, pre, code, data;   // rest: QBE's functions, behind the types; pre: what is not a function
  std::vector<std::string> refs;
  long done = 0, refused = 0, nth = 0;
  bool need = false;
  Files src;
  if (!whole) {
    Pool pool;
    int labels = 0;
    try {
      for (const Piece &p : split(in)) {
        if (!p.fn) {
          parse_type(m, p.text);
          src.read(p.text);
          pre.append(p.text);
          emit_data(p.text, data, m.opt);
          continue;
        }
        size_t mark = code.size();
        try {
          if (nth++; to >= 0 && (nth <= from || nth > to)) throw Refuse{"not asked for"};
          Fn f = parse_function(m, p.text);
          f.file = src.cur;
          build_cfg(f);
          make_ssa(f);
          promote(f);
          if (m.opt.csky) soften(m, f);
          if (m.opt.words()) split_longs(m, f);
          optimize(m, f);
          MFn mf = select(m, f, pool);
          allocate(mf);
          emit(m, mf, code, labels, refs);
          done++;
          continue;
        } catch (const Refuse &r) {
          if (stats) fprintf(stderr, "pathb-cg: %.*s: %s\n", (int)p.name.size(), p.name.data(), r.why.c_str());
          if (why.empty()) why = std::string(p.name) + ": " + r.why;
        } catch (const Error &e) {
          if (strict || stats) fprintf(stderr, "pathb-cg: %.*s: error: %s\n", (int)p.name.size(), p.name.data(), e.why.c_str());
          if (strict) return 1;
          if (why.empty()) why = std::string(p.name) + ": error: " + e.why;
        }
        code.resize(mark);
        refused++;
        need = true;
        types(pre, rest);
        pre.clear();
        rest.append(p.text);
      }
    } catch (const Error &e) {
      if (strict) return fprintf(stderr, "pathb-cg: %s\n", e.why.c_str()), 1;
      whole = true;
      why = e.why;
    }
    emit_pool(pool, code, m.opt);
  }
  if (stats) fprintf(stderr, "pathb-cg: %ld compiled, %ld refused%s\n", done, refused, whole ? ", all to QBE" : "");
  std::string out;
  if (whole || need) {
    if (access(path.c_str(), X_OK) != 0) {
      if (why.empty()) why = other ? "it does not have this target" : "it does not have one of the options";
      return fprintf(stderr, "pathb-cg: %s (and no QBE at %s to compile it)\n", why.c_str(), path.c_str()), 1;
    }
    if (int st = qbe(path, args, whole ? in : rest, out)) return st;
  } else {
    if (code16) out = ".code16gcc\n";
    for (size_t k = 0; k < src.name.size(); k++) out += ".file " + std::to_string(k + 1) + " " + src.name[k] + "\n";
  }
  if (!whole) {
    for (const std::string &r : refs)   // (one definition of each in the file)
      if (out.find("\nDW.ref." + r + ":\n") == out.npos) emit_ref(r, code, m.opt);
    out += data;
    out += code;
    if (!m.opt.apple && !m.opt.win) out += ".section .note.GNU-stack,\"\",@progbits\n";   // (last, as QBE's: scripts/pathb-function-cache.rb)
  }
  int fd = outfile == "-" ? 1 : open(outfile.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
  if (fd < 0 || !writeall(fd, out)) return fprintf(stderr, "pathb-cg: cannot write '%s'\n", outfile.c_str()), 1;
  return 0;
}
