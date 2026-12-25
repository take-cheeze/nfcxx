#include "repl.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <map>

#include "build.hpp"
#include "flake.hpp"
#include "helper.hpp"

namespace {
const char *help = R"(The following commands are available:

  <expr>                       Evaluate and print an expression
  <x> = <expr>                 Give a name to an expression
  :a, :add <expr>              Add the attributes of a set to the scope
  :b <expr>                    Build a derivation
  :bl <expr>                   Build a derivation, with links ./repl-result-OUTPUT to it
  :e, :edit <expr>             Open a package or function in $EDITOR
  :i <expr>                    Build a derivation and add it to the profile
  :l, :load <path>             Load a Nix file and add its attributes to the scope
  :lf, :load-flake <ref>       Load a flake and add its attributes to the scope
  :ll, :last-loaded            Show the names that were added last
  :log <expr>                  Show the log of a derivation's build
  :p, :print <expr>            Print a value with all that is in it, a string as it is
  :q, :quit                    Leave
  :r, :reload                  Load all files and flakes again
  :sh <expr>                   Start a shell with a derivation's build environment
  :t <expr>                    Say what kind of value an expression has
  :te, :trace-enable [bool]    Show all traces of errors or not
  :u <expr>                    Build a derivation and start a shell with it
  :doc <expr>                  Say what a function takes
  :?, :help                    This text
)";
const char *debugHelp = R"(
In the debugger:

  :bt, :backtrace              Show the calls that led here
  :env                         Show the names in scope
  :st [number]                 Show a call, and go to it: its names are in scope then
  :c, :continue                Go on, to the next error, breakpoint or end
  :s, :step                    Go on, to the next call
  :q, :quit                    End the evaluation
)";

struct Printer {
  bool colour, deep;
  std::set<const void *> seen;
  Str r;
  void paint(const char *c, const Str &s) { r += colour ? Str("\x1b[") + c + "m" + s + "\x1b[0m" : s; }
  // a set or list with more than one element, or with one that is not simple, has a line for each
  static bool lines(size_t n, Value *one) {
    if (n != 1) return n > 1;
    Tag t = one->tag();
    return t == tAttrs || t == tList || t <= tBlackhole;
  }
  void inner(Value &v, const Str &pad, int depth) {
    try {
      force(v);
      value(v, pad, depth);
    } catch (EvalError &e) {
      if (interrupted) throw;
      paint("31;1", Str("«error: ") + e.what() + "»");
    }
  }
  static void tryForce(Value &v) {
    try {
      force(v);
    } catch (EvalError &) {
      if (interrupted) throw;
    }
  }
  void value(Value &v, const Str &pad, int depth) {
    const Str in = pad + "  ";
    switch (v.tag()) {
      case tInt: case tFloat: case tBool: case tNull: return paint("36;1", printValue(v));
      case tString: return paint("35;1", printValue(v));
      case tPath: return paint("32;1", printValue(v));
      case tAttrs: {
        if (isDerivation(v)) return paint("32;1", printValue(v));
        if (v.at->n && !seen.insert(v.at).second) return paint("35;1", "«repeated»");
        if (depth > 0 && !deep) return void(r += "{ ... }");
        if (!v.at->n) return void(r += "{ }");
        auto all = v.at->sorted();
        if (all.size() == 1) tryForce(*all[0]->v);
        bool many = lines(all.size(), all[0]->v);
        r += "{";
        for (auto *a : all) {
          r += (many ? "\n" + in : " ") + printName(symName(a->name)) + " = ";
          inner(*a->v, in, depth + 1);
          r += ";";
        }
        r += many ? "\n" + pad + "}" : " }";
        return;
      }
      case tList: {
        if (v.size() && !seen.insert(v.l).second) return paint("35;1", "«repeated»");
        if (depth > 0 && !deep) return void(r += "[ ... ]");
        if (!v.size()) return void(r += "[ ]");
        if (v.size() == 1) tryForce(*v.l[0]);
        bool many = lines(v.size(), v.l[0]);
        r += "[";
        for (size_t i = 0; i < v.size(); i++) r += many ? "\n" + in : " ", inner(*v.l[i], in, depth + 1);
        r += many ? "\n" + pad + "]" : " ]";
        return;
      }
      default: return paint("34;1", printValue(v));
    }
  }
};

struct Repl {
  const ReplHooks &h;
  LineEditor &lines = editor();
  static LineEditor &editor() {   // one, as it reads more than a line from a pipe
    static LineEditor e(getEnv("XDG_DATA_HOME", getEnv("HOME") + "/.local/share") + "/nix/repl-history");
    return e;
  }
  bool colour = isatty(1) && getEnv("NO_COLOR").empty() && getEnv("TERM") != "dumb";
  std::map<Str, Value *, std::less<>, GcAlloc<std::pair<const Str, Value *>>> scope;   // like ENV found by the collector: this is on the stack
  StaticEnv *names = nullptr;   // of the scope as it is, made when it is needed: functions keep the one that they were made with
  Env *env = nullptr;
  std::vector<std::pair<char, Str>> loaded;   // 'f'ile, fla'k'e or 'i'nstallable
  Strs last;
  // the debugger: where the evaluation is, and the call that is looked at
  std::vector<DebugFrame *> frames;
  size_t frame = 0;
  EvalError *error = nullptr;
  bool debugger = false, quit = false;
  explicit Repl(const ReplHooks &hooks) : h(hooks) {}

  void showFrame(size_t i) {
    const DebugFrame &f = *frames[i];
    printf("%zu: %s\n", i, !i && error ? (Str("error: ") + error->what()).c_str() : f.text.empty() ? "while evaluating an expression" : f.text.c_str());
    if (Str at = posStr(!i && error && error->pos ? error->pos : f.pos); !at.empty()) printf("   at %s\n", at.c_str());
  }
  void goTo(size_t i) {
    frame = i, scope.clear(), names = nullptr;
  }
  std::pair<StaticEnv *, Env *> around() const {   // of the call that is looked at, or of the nearest around it whose names are known
    for (size_t i = frame; i < frames.size(); i++)
      if (StaticEnv *s = frames[i]->e ? scopeOf(frames[i]->e) : nullptr) return {s, frames[i]->env};
    return {baseStatic(), baseEnv()};
  }
  void showEnv() const {
    int level = 0;
    for (StaticEnv *s = around().first; s; s = s->up) {
      Strs l;
      for (auto &[k, n] : s->vars)
        if (const Str &x = symName(k); s != baseStatic() || !startsWith(x, "__")) l.push_back(x);
      std::sort(l.begin(), l.end());
      printf("Env level %d%s\n%s\n\n", level++, s->with ? " (a 'with')" : "", joinStr(" ", l).c_str());
    }
  }
  // true: it was one of the debugger's. GO: false to leave
  bool debugCommand(const Str &c, const Str &arg, bool &go) {
    if (c == ":bt" || c == ":backtrace")
      for (size_t i = 0; i < frames.size(); i++) showFrame(i), puts("");
    else if (c == ":st") {
      if (!arg.empty()) {
        if (arg.size() > 6 || arg.find_first_not_of("0123456789") != Str::npos || std::stoul(arg) >= frames.size()) throw Error("there is no call '" + arg + "'; see :bt");
        goTo(std::stoul(arg));
      }
      showFrame(frame);
    } else if (c == ":env") showEnv();
    else if (c == ":c" || c == ":continue") go = false;
    else if (c == ":s" || c == ":step") go = false, nixState().stepping = true;
    else if (c == ":q" || c == ":quit") go = false, quit = true;
    else return false;
    return true;
  }

  void bindScope() {
    if (names) return;
    names = new StaticEnv, env = allocEnv(scope.size());
    std::tie(names->up, env->up) = around();
    uint32_t n = 0;
    for (auto &[k, v] : scope) names->vars.push_back({intern(k), n}), env->v[n++] = v;
    names->sort();
  }
  Expr *parse(const Str &s, bool &binds) { return bindScope(), parseLine(s, absPath("."), names, binds); }
  void eval(const Str &s, Value &v) {
    bool binds = false;
    Expr *e = parse(s, binds);
    if (!e || binds || trim(s).empty()) throw Error(trim(s).empty() ? "this command needs an expression" : "'" + trim(s) + "' is not a whole expression");
    e->eval(env, v);
    force(v);
  }
  void addAll(Value &v, bool say = true) {
    try {
      forceAttrs(v, 0);
    } catch (EvalError &e) {
      e.trace.insert(e.trace.begin(), "while evaluating an attribute set to be merged in the global scope");
      throw;
    }
    last.clear();
    for (auto *a : v.at->sorted()) scope[symName(a->name)] = a->v, last.push_back(symName(a->name));
    names = nullptr;
    if (!say) return;
    logMsg("Added " + std::to_string(last.size()) + " variables.");
    size_t n = std::min<size_t>(last.size(), 20);
    if (n) logMsg(joinStr(", ", Strs(last.begin(), last.begin() + (long)n)));
    if (n < last.size()) logMsg("... and " + std::to_string(last.size() - n) + " more; view with :ll");
  }
  void load(char kind, const Str &what) {
    if (kind == 'i') {
      logMsg("Loading installable '" + what + "'...");
      return addAll(*h.installable(what));
    }
    if (kind == 'k') return addAll(*h.flake(what));
    Value *v = newValue();
    if (what.size() > 2 && what[0] == '<' && what.back() == '>') evalText("import " + what, absPath("."), *v);
    else evalFile(absPath(startsWith(what, "~/") ? getEnv("HOME") + what.substr(1) : what), *v);
    h.autoCall(*v);
    addAll(*v);
  }
  void remember(char kind, const Str &what) {
    std::erase(loaded, std::pair{kind, what});
    loaded.push_back({kind, what});
  }
  Str derivation(const Str &s, const char *what) {
    Value v;
    eval(s, v);
    if (!isDerivation(v)) throw Error(Str("expression does not evaluate to a derivation, so I can't ") + what + " it");
    return h.drvPath(v);
  }
  std::map<Str, Str> build(const Str &drv) {
    std::map<Str, Str> r;
    StrSet want;
    for (auto &[k, o] : store.readDrv(drv).outputs) r[k] = o.path, want.insert(drv + "!" + k);
    realise(want);
    return r;
  }
  Str installed(const Str &s) {   // the output that a shell or profile takes
    Str d = derivation(s, "build");
    auto o = build(d);
    return o.count("out") ? o["out"] : o.begin()->second;
  }
  void tool(Strs args) {
    Strs a{toolPath, "--store", storeRoot};
    a.insert(a.end(), args.begin(), args.end());
    if (int rc = hostTerminal(a)) logMsg("exit code " + std::to_string(rc));
  }
  void editFile(const Str &s) {
    Value v;
    eval(s, v);
    Str file;
    int line = 1;
    auto place = [&](Pos p) {
      auto i = posInfo(p);
      file = i.file, line = i.line;
    };
    if (v.tag() == tPath || v.tag() == tString) file = Str(v.sv());
    else if (v.tag() == tLambda) place(v.lambda()->pos);
    else if (v.tag() == tAttrs) {
      Value *p = nullptr;
      if (auto *m = v.at->find(intern("meta"))) {
        force(*m->v);
        if (m->v->tag() == tAttrs)
          if (auto *x = m->v->at->find(intern("position"))) force(*(p = x->v));
      }
      if (p && p->tag() == tString) {   // FILE:LINE
        file = Str(p->sv());
        size_t c = file.rfind(':');
        if (c != Str::npos) line = atoi(file.c_str() + c + 1), file.resize(c);
      } else if (isDerivation(v)) throw Error("this package does not say where it is defined");
      else place(v.at->pos);
    }
    if (file.empty() || file[0] != '/' || !exists(file)) throw Error("there is no file to edit for this value");
    Str ed = getEnv("VISUAL", getEnv("EDITOR", "vi")), base = ed.substr(ed.rfind('/') + 1);
    bool plus = false;
    for (auto *x : {"vi", "nano", "emacs", "kak"}) plus = plus || base.find(x) != Str::npos;
    hostTerminal({"/bin/sh", "-c", ed + " \"$@\"", "sh", plus ? "+" + std::to_string(line) : hostPath(file), hostPath(file)});
    reload();
  }
  void reload() {
    forgetFiles(), h.forget();
    scope.clear(), names = nullptr;
    auto all = loaded;
    for (auto &[k, w] : all) {
      if (k == 'f') logMsg("Loading \"" + w + "\"...");
      if (k == 'k') logMsg("Loading flake '" + w + "'...");
      load(k, w);
    }
  }
  void doc(const Str &s) {
    Value v;
    eval(s, v);
    if (v.tag() == tPrimOp) {
      auto *p = v.prim();
      printf("builtins.%s: a built-in function of %d argument%s\nhttps://nix.dev/manual/nix/2.34/language/builtins.html#builtins-%s\n", p->name.c_str(), p->arity,
             p->arity == 1 ? "" : "s", p->name.c_str());
    } else if (v.tag() == tLambda) {
      auto *l = v.lambda();
      printf("Function%s\n… defined at %s\n", l->name ? (" " + symName(l->name)).c_str() : "", posStr(l->pos).c_str());
      if (!l->hasFormals) return;
      puts("… takes a set with");
      auto f = l->formals;
      std::sort(f.begin(), f.end(), [](auto &a, auto &b) { return symName(a.name) < symName(b.name); });
      for (auto &x : f) printf("  %s%s\n", symName(x.name).c_str(), x.def ? " (optional)" : "");
      if (l->ellipsis) puts("  ...");
    } else throw Error("value does not have documentation");
  }
  void print(Value &v, bool deep) {
    if (deep && v.tag() == tString) {
      fwrite(v.sv().data(), 1, v.sv().size(), stdout), puts("");
      return;
    }
    Printer p{colour, deep, {}, {}};
    p.value(v, "", 0);
    puts(p.r.c_str());
  }

  // false: the end. MORE: the text is the beginning of something
  bool run(const Str &text, bool &more) {
    Str s = trim(text), c, arg;
    if (!s.empty() && s[0] == ':') {
      size_t e = s.find_first_of(" \t\n");
      c = s.substr(0, e), arg = e == Str::npos ? "" : trim(s.substr(e));
    }
    if (bool go = true; debugger && debugCommand(c, arg, go)) return go;
    if (c.empty()) {
      bool binds = false;
      Expr *x = parse(text, binds);
      if (!x) return more = true;
      Value v;
      x->eval(env, v);
      if (binds) {
        for (uint32_t i = 0; i < v.at->n; i++) scope[symName(v.at->a[i].name)] = v.at->a[i].v;
        names = nullptr;
      } else force(v), print(v, false);
    } else if (c == ":q" || c == ":quit") return false;
    else if (c == ":?" || c == ":help") fputs(help, stdout), fputs(debugger ? debugHelp : "", stdout);
    else if (c == ":a" || c == ":add") {
      Value v;
      eval(arg, v), addAll(v);
    } else if (c == ":l" || c == ":load" || c == ":lf" || c == ":load-flake") {
      bool flake = c.size() > 2 && c != ":load";
      if (arg.empty()) {
        if (!flake) throw Error("this command needs a path");
        arg = ".";
      }
      load(flake ? 'k' : 'f', arg), remember(flake ? 'k' : 'f', arg);
    } else if (c == ":ll" || c == ":last-loaded") {
      for (auto &x : last) puts(x.c_str());
    } else if (c == ":r" || c == ":reload") reload();
    else if (c == ":p" || c == ":print") {
      if (arg.empty()) return true;
      Value v;
      eval(arg, v), print(v, true);
    } else if (c == ":t") {
      Value v;
      eval(arg, v);
      Str t = typeName(v, true);
      if (v.tag() == tPrimOp || v.tag() == tPrimOpApp) {
        Value *q = &v;
        while (q->tag() == tPrimOpApp) q = q->left();
        t = (v.tag() == tPrimOp ? "the built-in function '" : "the partially applied built-in function '") + q->prim()->name + "'";
      }
      puts(t.c_str());
    } else if (c == ":b" || c == ":bl") {
      auto o = build(derivation(arg, "build"));
      puts("\nThis derivation produced the following outputs:");
      for (auto &[k, p] : o) {
        Str at = k;
        if (c == ":bl") store.addRoot(absPath("repl-result-" + k), p), at = "./repl-result-" + k;
        printf("  %s -> %s\n", at.c_str(), p.c_str());
      }
    } else if (c == ":i") tool({"profile", "add", installed(arg)});
    else if (c == ":u") tool({"shell", installed(arg)});
    else if (c == ":sh") tool({"develop", derivation(arg, "build")});
    else if (c == ":log") {
      Str d = derivation(arg, "show the log of"), l = buildLog(d);
      if (l.empty()) throw Error("there is no build log for '" + d + "'");
      fputs(l.c_str(), stdout);
    } else if (c == ":e" || c == ":edit") editFile(arg);
    else if (c == ":doc") doc(arg);
    else if (c == ":te" || c == ":trace-enable") {
      if (!arg.empty() && arg != "true" && arg != "false") throw Error("unexpected argument '" + arg + "' to " + c);
      conf.showTrace = arg.empty() ? !conf.showTrace : arg == "true";
      puts(conf.showTrace ? "showing error traces" : "not showing error traces");
    } else throw Error("unknown command '" + c + "'");
    return true;
  }
  void failed(const std::exception &e) {
    auto *x = dynamic_cast<const EvalError *>(&e);
    fflush(stdout);
    if (interrupted) logMsg("");   // after the terminal's ^C
    logMsg("error: " + (x ? x->full() : Str(e.what())));
  }

  Strs candidates(const Str &word, bool first) {
    Strs r;
    if (first && word[0] == ':') {
      for (auto *x : {":add", ":b", ":bl", ":doc", ":edit", ":help", ":i", ":last-loaded", ":load", ":load-flake", ":log", ":print", ":quit", ":reload", ":sh", ":t",
                      ":trace-enable", ":u"})
        if (startsWith(x, word)) r.push_back(x);
      return r;
    }
    if (size_t slash = word.rfind('/'); slash != Str::npos) {
      Str dir = word.substr(0, slash + 1), at = startsWith(dir, "~/") ? getEnv("HOME") + dir.substr(1) : dir;
      if (!isDir(at)) return r;
      for (auto &n : listDir(at))
        if (startsWith(n, word.substr(slash + 1))) r.push_back(dir + n + (isDir(at + n) ? "/" : ""));
      return r;
    }
    size_t dot = word.rfind('.');
    if (dot == Str::npos) {
      for (auto &[k, v] : scope)
        if (startsWith(k, word)) r.push_back(k);
      for (StaticEnv *s = around().first; s; s = s->up) for (auto &[k, n] : s->vars)
        if (const Str &s = symName(k); startsWith(s, word) && (!startsWith(s, "__") || startsWith(word, "__"))) r.push_back(s);
    } else try {
        Value v;
        eval(word.substr(0, dot), v);
        if (v.tag() != tAttrs) return r;
        for (auto *a : v.at->sorted())
          if (Str n = printName(symName(a->name)); startsWith(n, word.substr(dot + 1))) r.push_back(word.substr(0, dot + 1) + n);
      } catch (Error &) {
      }
    std::sort(r.begin(), r.end());
    r.erase(std::unique(r.begin(), r.end()), r.end());
    return r;
  }
};
}  // namespace

namespace {
void talk(Repl &r, const Strs &first) {
  auto guard = [&](const std::function<void()> &f) {   // a Control-C from just before F counts
    try {
      f();
    } catch (std::exception &e) {
      r.failed(e);
    }
    interrupted = 0;
    fflush(stdout);
  };
  struct sigaction a{}, was;
  a.sa_handler = [](int) { interrupted = 1; };
  a.sa_flags = SA_RESTART;
  sigaction(SIGINT, &a, &was);
  for (auto &x : first) guard([&] { r.remember('i', x), r.load('i', x); });
  r.lines.complete = [&](const Str &w, bool f) {
    Strs l;
    guard([&] { l = r.candidates(w, f); });
    return l;
  };
  Str text;
  for (;;) {
    auto l = r.lines.read(text.empty() ? "nix-repl> " : "        > ");
    if (!l) {
      if (!text.empty()) logMsg("error: the input ends in the middle of an expression");
      break;
    }
    if (r.lines.interrupted) {
      text.clear();
      continue;
    }
    r.lines.add(*l);
    if (!text.empty()) text += "\n";
    text += *l;
    bool more = false, go = true;
    guard([&] { go = r.run(text, more); });
    if (!go) break;
    if (more) continue;
    text.clear();
    puts(""), fflush(stdout);
  }
  sigaction(SIGINT, &was, nullptr);
}
}  // namespace

int repl(const Strs &installables, bool fileOrExpr, const ReplHooks &h) {
  Repl r(h);
  logMsg("Nix (nfcxx) 2.34.6\nType :? for help.");
  return talk(r, installables.empty() && fileOrExpr ? Strs{""} : installables), 0;
}

const ReplHooks *debugHooks = nullptr;
void debugStop(EvalError *e, const Str &why) {
  if (!nixState().debugging || !debugHooks || interrupted) return;
  if (e && nixState().tryDepth && conf.on("ignore-try")) return;
  Repl r(*debugHooks);
  r.debugger = true, r.error = e;
  // what is shown, and first where it is, even if that has no text of its own
  for (DebugFrame *f = nixState().debugTop; f; f = f->up)
    if (!f->text.empty() || f == nixState().debugTop) r.frames.push_back(f);
  if (r.frames.empty()) return;
  if (e) logMsg("error: " + e->full());
  if (!why.empty()) logMsg(why);
  if (e && nixState().tryDepth) logMsg("\nThis exception occurred in a 'tryEval' call. Use '--ignore-try' to skip these.");
  logMsg("\nNix (nfcxx) 2.34.6 debugger\nType :? for help.");
  if (nixState().stepping) r.showFrame(0);
  nixState().stepping = nixState().debugging = false;   // what is typed is not debugged
  DebugFrame *top = nixState().debugTop;
  talk(r, {});
  nixState().debugTop = top;
  if (!r.quit) return void(nixState().debugging = true);
  nixState().stepping = false;
  EvalError end = e ? EvalError(*e) : EvalError(why.empty() ? "the evaluation was ended in the debugger" : "breakpoint reached");
  end.debugged = true;
  throw end;
}
