// The module level of scripts/pathb-ptx-emit.rb's emit_module (emit_module.cpp): the functions of the module, the ones the
// kernels reach, their order and their text, after the declarations (module_decls.cpp). The Ruby's refusals and exit statuses
// are the same.
//
// The module is read in two passes over its chunks (ModuleText). The first keeps each function's name, its linkage and the
// functions it names, and the non-function forms (a few kilobytes); the second keeps the text of the functions the kernels
// reach. A function's form is parsed from its text when the emitter sets it up or compiles it, and dropped after its compile.
// So the forms of the module are never all in memory, and neither is the text of the dead functions. A module that the chunks
// do not give as parse_forms_chunked gives them is read whole, as before.
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "emit_fn.hpp"
#include "emit_module.hpp"
#include "ir.hpp"
#include "lower_types.hpp"
#include "module_decls.hpp"

// The PTX ISA version for a target: sm_100 and later need PTX 8.7 (CUDA 12.8); earlier targets keep 8.0.
static std::string ptx_version_for(const std::string &sm) {
  size_t p = sm.find("sm_");
  int n = std::atoi(sm.c_str() + (p == std::string::npos ? 0 : p + 3));
  return n >= 100 ? "8.7" : "8.0";
}


namespace {

std::string head_of(const Node &x) {
  if (x.kind != Node::List || x.items.empty() || x.items[0].kind != Node::Atom) return "";
  return x.items[0].text;
}

// Whether x is a list whose head is the atom h.
bool head_is(const Node &x, const char *h) { return head_of(x) == h; }

// The names of the functions a form calls directly (the `&"name"` callee of every `call`, and the function addresses),
// in order, with repeats (the Ruby's collect_calls).
void collect_calls(const Node &x, std::vector<std::string> &acc) {
  // a function whose address is taken (a function pointer value) is reachable too: it must be emitted
  if (x.kind == Node::Sym && x.sig == '&') {
    acc.push_back(x.text);
    return;
  }
  if (x.kind != Node::List) return;
  if (head_of(x) == "call" && x.items.size() > 2 && x.items[2].kind == Node::Sym && x.items[2].sig == '&')
    acc.push_back(x.items[2].text);
  for (const Node &y : x.items) collect_calls(y, acc);
}

// The names collect_calls gives for a form, in order, without repeats (the filter of a callee set commutes with this).
std::vector<std::string> named_functions(const Node &form) {
  std::vector<std::string> all, out;
  collect_calls(form, all);
  std::set<std::string> seen;
  for (const std::string &c : all)
    if (seen.insert(c).second) out.push_back(c);
  return out;
}

// The callees of a function that are among the names keep accepts, in order, without repeats.
std::vector<std::string> callees_among(const std::vector<std::string> &named, const std::set<std::string> &names) {
  std::vector<std::string> out;
  for (const std::string &c : named)
    if (names.count(c)) out.push_back(c);
  return out;
}

// Whether name is in a call cycle: it is reachable from one of its own callees.
bool in_call_cycle(const std::string &name, const std::map<std::string, std::vector<std::string>> &callees) {
  std::set<std::string> seen;
  std::vector<std::string> stack{name};
  while (!stack.empty()) {
    const std::string f = stack.back();
    stack.pop_back();
    auto it = callees.find(f);
    if (it == callees.end()) continue;
    for (const std::string &c : it->second) {
      if (c == name) return true;
      if (seen.insert(c).second) stack.push_back(c);
    }
  }
  return false;
}

// Insertion-ordered map from a key to a value, as the Ruby hash that the callers iterate in order.
struct OrderedMap {
  std::vector<std::pair<std::string, std::string>> entries;
  std::map<std::string, size_t> index;
  void set(const std::string &k, const std::string &v) {
    auto it = index.find(k);
    if (it != index.end()) {
      entries[it->second].second = v;
    } else {
      index[k] = entries.size();
      entries.push_back({k, v});
    }
  }
};

// A function of the module as the scan records it: its name, its linkage, the function names its form has, its index among
// the module's functions, and where its form is: its chunk (its text is kept by the second pass), or else the whole-text form.
struct FnRec {
  std::string name;
  bool is_static = false;   // static_fn?: a (static) child of the form
  bool is_weak = false;     // a (weak) child: a template instance or inline function, which any unit may define
  std::vector<std::string> named;   // collect_calls' names, without repeats
  size_t index = 0;
  size_t chunk = 0;                  // the chunk of the form (chunked scans)
  std::shared_ptr<std::string> text; // the chunk's text (set by the second pass)
  const Node *whole_form = nullptr;  // the form (whole-text scans)
};

FnRec record(const Node &form, const std::string &name, size_t index) {
  FnRec r;
  r.name = name;
  r.index = index;
  r.named = named_functions(form);
  for (const Node &x : form.items) {
    if (head_is(x, "static")) r.is_static = true;
    if (head_is(x, "weak")) r.is_weak = true;
  }
  return r;
}

// The module's top-level forms, as the scan leaves them: the functions and the other forms, in order.
struct Scan {
  std::vector<FnRec> fns;
  std::vector<Node> nonfn;
};

// The scan of the module chunk by chunk: each chunk is parsed alone and dropped after it. Returns false where the chunks do not
// give the module's forms as parse_forms_chunked does (a chunk that does not parse, a function that is not a chunk of its own,
// a repeated name): the caller then reads the whole text.
bool scan_chunks(const ModuleText &text, Scan &out) {
  std::set<std::string> names;
  bool ok = true;
  text.each_chunk([&](size_t i, const std::string &chunk) {
    if (!ok) return;
    std::vector<Node> forms;
    try {
      forms = parse_text_forms(chunk);
    } catch (const BadIR &) {
      ok = false;
      return;
    }
    const bool is_fn = chunk.compare(0, 9, "(function") == 0;
    if (!is_fn) {
      for (Node &f : forms) {
        if (head_is(f, "function")) {
          ok = false;
          return;
        }
        out.nonfn.push_back(std::move(f));
      }
      return;
    }
    std::string name;
    if (forms.size() != 1 || !head_is(forms[0], "function") || !chunk_function_name(chunk, name) ||
        !names.insert(name).second) {
      ok = false;
      return;
    }
    FnRec r = record(forms[0], name, out.fns.size());
    r.chunk = i;
    out.fns.push_back(std::move(r));
  });
  return ok;
}

// The scan of the whole module's forms (parse_forms_chunked's), where the functions' forms stay in whole.
void scan_whole(std::vector<Node> &whole, Scan &out) {
  for (size_t k = 0; k < whole.size(); k++) {
    if (head_is(whole[k], "function")) {
      const Node &form = whole[k];
      std::string name = form.items.size() > 1 ? form.items[1].text : "";
      FnRec r = record(form, name, out.fns.size());
      r.whole_form = &form;
      out.fns.push_back(std::move(r));
    } else {
      out.nonfn.push_back(std::move(whole[k]));
    }
  }
}

}  // namespace

namespace {

bool ident_char(char c) {
  return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

// The data declarations (by index) that a function's text mentions: its identifiers that are data symbols, sorted.
std::vector<size_t> referenced_data(const std::string &t, const std::unordered_map<std::string, size_t> &data_of) {
  std::vector<size_t> out;
  const size_t n = t.size();
  size_t i = 0;
  while (i < n) {
    if (!ident_char(t[i])) {
      i++;
      continue;
    }
    size_t j = i;
    while (j < n && ident_char(t[j])) j++;
    auto it = data_of.find(t.substr(i, j - i));
    if (it != data_of.end()) out.push_back(it->second);
    i = j;
  }
  std::sort(out.begin(), out.end());
  out.erase(std::unique(out.begin(), out.end()), out.end());
  return out;
}

size_t count_lines(const std::string &t) { return static_cast<size_t>(std::count(t.begin(), t.end(), '\n')); }

// body(k) for k in [0, n), on up to jobs threads (each k once; the bodies must not share what they write)
void parallel_for(size_t n, unsigned jobs, const std::function<void(size_t)> &body) {
  const size_t t = std::max<size_t>(1, std::min<size_t>(jobs, n));
  if (t == 1) {
    for (size_t k = 0; k < n; k++) body(k);
    return;
  }
  std::atomic<size_t> next{0};
  auto work = [&]() {
    for (size_t k; (k = next.fetch_add(1)) < n;) body(k);
  };
  std::vector<std::thread> threads;
  for (size_t i = 0; i < t; i++) threads.emplace_back(work);
  for (std::thread &th : threads) th.join();
}

}  // namespace

// The module text of the emit: one module of the kernels' closure (budget null), or the modules of the kernels partitioned
// within the budget (see emit_module_groups).
unsigned g_emit_jobs = 1;

static void emit_impl(const ModuleText &text, const std::string &sm, const std::vector<std::string> &kernels_in,
                      const GroupBudget *budget, const std::function<void(const std::string &)> &sink,
                      const GroupSink &group_sink) {
  Scan scan;
  std::vector<Node> whole;
  const bool chunked = scan_chunks(text, scan);
  if (!chunked) {
    scan = Scan();
    whole = parse_forms_chunked(text.whole());
    scan_whole(whole, scan);
  }

  // The module's declarations first: they name the data symbols the functions look their @name operands up in. (The
  // declarations' text is written after the functions are lowered, when the flags are known.)
  ModuleSymbols syms;
  DataDecls dd = collect_data_decls(scan.nonfn, &syms);
  if (scan.fns.empty()) throw BadIR("no function in the IR");

  // A listed kernel is named as the source names it (cuda-rewrite.rb --kernels writes plain names). A C++ function's IR
  // name is its Itanium mangled name, so a plain name matches by the rule --embed uses (embed.cpp). "=NAME" (--kernel-ir)
  // is the IR name: in the merged module of a link (-flto) the plain names of two units can be the same.
  std::vector<std::string> kernels;
  for (const std::string &k : kernels_in) {
    std::vector<std::string> hits;
    if (!k.empty() && k[0] == '=') {
      const std::string exact = k.substr(1);
      bool found = false;
      for (const FnRec &fn : scan.fns) found = found || fn.name == exact;
      if (!found) throw BadIR("no function named " + exact + " in the IR");
      kernels.push_back(exact);
      continue;
    }
    for (const FnRec &fn : scan.fns) {
      const std::string &n = fn.name;
      if (n == k || n.rfind("_Z" + std::to_string(k.size()) + k, 0) == 0) hits.push_back(n);
    }
    if (hits.empty()) throw BadIR("no function named " + k + " in the IR");
    if (hits.size() > 1) throw BadIR(std::to_string(hits.size()) + " functions named " + k + " in the IR");
    kernels.push_back(hits[0]);
  }

  // Keep the functions reachable from the kernels: the listed kernels, or else the functions that are not static and
  // not called. A static function that nothing reaches is dead code (a C++ header's unused inline helper): it is not
  // emitted, rather than taken for a kernel (which could not return its value).
  std::set<std::string> all_names;
  for (const FnRec &fn : scan.fns) all_names.insert(fn.name);
  std::map<std::string, std::vector<std::string>> pre_callees;
  for (const FnRec &fn : scan.fns) pre_callees[fn.name] = callees_among(fn.named, all_names);
  std::set<std::string> pre_called;
  for (const auto &entry : pre_callees)
    for (const std::string &c : entry.second) pre_called.insert(c);
  std::vector<std::string> roots;
  if (kernels.empty()) {
    for (const FnRec &fn : scan.fns)
      if (!fn.is_static && !pre_called.count(fn.name)) roots.push_back(fn.name);
  } else {
    roots = kernels;
  }
  std::set<std::string> live;
  std::vector<std::string> stack = roots;
  while (!stack.empty()) {
    std::string n = stack.back();
    stack.pop_back();
    if (live.count(n) || !all_names.count(n)) continue;
    live.insert(n);
    for (const std::string &c : pre_callees[n]) stack.push_back(c);
  }
  std::vector<const FnRec *> kept;
  for (FnRec &fn : scan.fns) {
    if (live.count(fn.name)) {
      kept.push_back(&fn);
    } else {
      std::vector<std::string>().swap(fn.named);  // a dead function's names are not needed again
    }
  }
  std::map<std::string, std::vector<std::string>>().swap(pre_callees);

  // The text of the kept functions (the second pass over the chunks): the others are not read again.
  if (chunked) {
    std::map<size_t, std::shared_ptr<std::string>> wanted;
    for (const FnRec *r : kept) wanted[r->chunk] = nullptr;
    text.each_chunk([&](size_t i, const std::string &chunk) {
      auto it = wanted.find(i);
      if (it != wanted.end()) it->second = std::make_shared<std::string>(chunk);
    });
    for (FnRec &r : scan.fns) {
      auto it = wanted.find(r.chunk);
      if (it != wanted.end() && live.count(r.name)) r.text = it->second;
    }
  }

  // The functions of the module: each is parsed from its text when it is set up or compiled (Fn::setup).
  std::vector<std::unique_ptr<Fn>> fns;
  for (const FnRec *r : kept) {
    Fn::Loader load;
    if (r->whole_form) {
      const Node *form = r->whole_form;
      load = [form]() { return std::make_unique<Node>(*form); };
    } else {
      std::shared_ptr<std::string> chunk = r->text;
      load = [chunk]() {
        std::vector<Node> fs = parse_text_forms(*chunk);
        return std::make_unique<Node>(std::move(fs[0]));
      };
    }
    fns.push_back(std::make_unique<Fn>(r->name, r->index, std::move(load)));
  }

  std::map<std::string, Fn *> by_name;
  for (const auto &fn : fns) by_name[fn->name()] = fn.get();
  std::map<std::string, std::vector<std::string>> callees;
  std::set<std::string> kept_names;
  for (const auto &fn : fns) kept_names.insert(fn->name());
  for (const FnRec *r : kept) callees[r->name] = callees_among(r->named, kept_names);
  OrderedMap called;  // callee => its caller (the last caller in order)
  for (const FnRec *r : kept)
    for (const std::string &c : callees[r->name]) called.set(c, r->name);
  if (kernels.empty()) {
    for (const auto &fn : fns) fn->kernel = called.index.count(fn->name()) == 0;
  } else {
    for (const std::string &k : kernels)
      if (!by_name.count(k)) throw BadIR("no function named " + k + " in the IR");
    for (const auto &fn : fns) {
      fn->kernel = false;
      for (const std::string &k : kernels)
        if (k == fn->name()) fn->kernel = true;
    }
    for (const auto &[c, caller] : called.entries)
      if (by_name[c]->kernel) throw Refused("kernel " + c + " is called by " + caller);
  }

  // A function in a call cycle is never inlined (Fn::inline_ok), so its calls stay calls, and it is declared before the
  // functions that call it (PTX wants the declaration first, and a cycle has no such order).
  for (const auto &fn : fns) fn->recursive = in_call_cycle(fn->name(), callees);

  // The functions of the module, for the calls and the function addresses: their kernel flags are final now.
  std::map<std::string, bool> functions;
  for (const auto &fn : fns) functions[fn->name()] = fn->kernel;
  const std::map<std::string, AggShape> aggs = abi_shapes(scan.nonfn);
  for (const auto &fn : fns) {
    fn->module_fns = &by_name;
    fn->mod = &syms;
    fn->functions = &functions;
    fn->aggs = &aggs;
  }
  // Each function is compiled and its text is taken; the text is kept until it is written (in the call order below).
  // Every function is set up first, in order (a refusal of its header is the first error, as it was when the first
  // compile that reached it set it up), and stays as setup left it: a copy of it is compiled, by one of g_emit_jobs
  // threads, so the callers that inline it read the same parameters, slots and frame whatever compiled before. The
  // forms are kept until the last compile (the callers inline from them).
  {
    // the setups are independent (each parses its own function), so they run on the emit's threads; the first error in
    // the module's order is raised, as the serial setup raised it
    std::vector<std::exception_ptr> errors(fns.size());
    parallel_for(fns.size(), g_emit_jobs, [&](size_t k) {
      try {
        fns[k]->setup();
      } catch (...) {
        errors[k] = std::current_exception();
      }
    });
    for (const std::exception_ptr &e : errors)
      if (e) std::rethrow_exception(e);
  }
  std::vector<std::string> texts(fns.size());
  std::vector<char> dynshared(fns.size(), 0), printf_used(fns.size(), 0);
  std::map<std::string, size_t> text_of;  // the function of a name: the last one, as by_name has it
  for (size_t k = 0; k < fns.size(); k++) text_of[fns[k]->name()] = k;
  {
    // a function's error is kept with it, and the first one in the module's order is raised (the serial compile's error)
    std::vector<std::exception_ptr> errors(fns.size());
    std::atomic<size_t> next{0};
    std::atomic<size_t> first_failed{fns.size()};
    auto work = [&]() {
      for (size_t k; (k = next.fetch_add(1)) < fns.size();) {
        // a function after one that failed is not compiled (one before it still is: its error comes first)
        if (k > first_failed.load()) continue;
        try {
          Fn copy(*fns[k]);
          copy.compile();
          texts[k] = copy.text();
          dynshared[k] = copy.uses_dynshared;
          printf_used[k] = copy.uses_printf;
        } catch (...) {
          errors[k] = std::current_exception();
          for (size_t f = first_failed.load(); k < f && !first_failed.compare_exchange_weak(f, k);) {
          }
        }
      }
    };
    const size_t jobs = std::max<size_t>(1, std::min<size_t>(g_emit_jobs, fns.size()));
    if (jobs == 1) {
      work();
    } else {
      std::vector<std::thread> threads;
      for (size_t t = 0; t < jobs; t++) threads.emplace_back(work);
      for (std::thread &t : threads) t.join();
    }
    for (const std::exception_ptr &e : errors)
      if (e) std::rethrow_exception(e);
  }
  for (size_t k = 0; k < fns.size(); k++) {
    fns[k]->uses_dynshared = dynshared[k] != 0;
    fns[k]->uses_printf = printf_used[k] != 0;
    fns[k]->release();
  }

  // The callees each function's PTX still names: a call the emitter inlined (--inline=device) is not in the text, so a
  // function that every caller inlined is dead in the module and is left out. Flash attention's tile kernel for a head
  // size of 256 inlines flash_attn_tile_iter twice: its .func (658K PTX lines) was emitted beside the two copies, and the
  // kernel went over the 2M-line budget. A name in the text is a call's target or a function's address. Only a static or
  // weak function is left out: one of external linkage is the module's interface, as nvcc keeps it.
  std::set<std::string> live_fns;
  {
    // the names each text has (the scans of the texts are independent: they run on the emit's threads)
    std::vector<std::set<std::string>> names_in(fns.size());
    parallel_for(fns.size(), g_emit_jobs, [&](size_t k) {
      std::set<std::string> &named = names_in[k];
      const std::string &t = texts[k];
      auto ident = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '$'; };
      for (size_t i = 0; i < t.size();) {
        if (!ident(t[i])) {
          i++;
          continue;
        }
        size_t j = i;
        while (j < t.size() && ident(t[j])) j++;
        std::string w = t.substr(i, j - i);
        if (w != fns[k]->name() && kept_names.count(w)) named.insert(w);
        i = j;
      }
    });
    for (size_t k = 0; k < fns.size(); k++) {
      const std::set<std::string> &named = names_in[k];
      std::vector<std::string> &cs = callees[fns[k]->name()];
      cs.erase(std::remove_if(cs.begin(), cs.end(), [&](const std::string &c) { return !named.count(c); }), cs.end());
      // an inlined callee's own calls are this function's now
      for (const std::string &c : named)
        if (std::find(cs.begin(), cs.end(), c) == cs.end()) cs.push_back(c);
    }
    std::vector<std::string> stack;
    for (size_t k = 0; k < fns.size(); k++)
      if (fns[k]->kernel || !(kept[k]->is_static || kept[k]->is_weak)) stack.push_back(fns[k]->name());
    while (!stack.empty()) {
      std::string f = stack.back();
      stack.pop_back();
      if (!live_fns.insert(f).second) continue;
      for (const std::string &c : callees[f]) stack.push_back(c);
    }
  }

  bool uses_dynshared = false, uses_printf = false;
  for (const auto &fn : fns) {
    uses_dynshared = uses_dynshared || fn->uses_dynshared;
    uses_printf = uses_printf || fn->uses_printf;
  }
  // The data each function's text mentions (the declarations it needs), and its size in PTX lines.
  std::unordered_map<std::string, size_t> data_of;  // emplace keeps the first declaration of a symbol
  for (size_t i = 0; i < dd.items.size(); i++) data_of.emplace(dd.items[i].sym, i);
  std::vector<std::vector<size_t>> refs(fns.size());
  std::vector<size_t> lines(fns.size());
  parallel_for(fns.size(), g_emit_jobs, [&](size_t k) {
    refs[k] = referenced_data(texts[k], data_of);
    lines[k] = count_lines(texts[k]);
  });
  // A constant whose initializer names other data (a table of string pointers) needs their declarations with its own.
  std::vector<std::vector<size_t>> decl_refs(dd.items.size());
  bool any_decl_refs = false;
  for (size_t d = 0; d < dd.items.size(); d++)
    if (dd.items[d].kind == DataDecl::Const && dd.items[d].line.find("generic(") != std::string::npos) {
      for (size_t r : referenced_data(dd.items[d].line, data_of))
        if (r != d) decl_refs[d].push_back(r);
      any_decl_refs = any_decl_refs || !decl_refs[d].empty();
    }
  if (any_decl_refs)
    for (auto &r : refs) {
      const size_t direct = r.size();
      for (size_t i = 0; i < direct; i++) r.insert(r.end(), decl_refs[r[i]].begin(), decl_refs[r[i]].end());
      std::sort(r.begin(), r.end());
      r.erase(std::unique(r.begin(), r.end()), r.end());
    }
  const std::string header = "// Generated by scripts/pathb-ptx-emit.rb from the Path B IR; do not edit.\n.version " + ptx_version_for(sm) +
                             "\n.target " + sm + "\n.address_size 64\n\n";

  // The functions in the call order: a callee is emitted before its first call (depth-first post-order), from the functions in
  // order that are members. Every member's callees are members too (see the partition), so the walk stays inside them.
  auto order_of = [&](const std::set<std::string> *only) {
    std::vector<std::string> ordered;
    std::set<std::string> seen;
    std::function<void(const std::string &)> visit = [&](const std::string &name) {
      if (!seen.insert(name).second) return;
      auto it = callees.find(name);
      if (it != callees.end())
        for (const std::string &c : it->second) visit(c);
      ordered.push_back(name);
    };
    for (const auto &fn : fns)
      if ((!only || only->count(fn->name())) && live_fns.count(fn->name())) visit(fn->name());
    return ordered;
  };

  if (!budget) {
    // One module: the declarations, with the string constants only when a function references them.
    std::vector<bool> keep(dd.items.size(), false);
    for (size_t i = 0; i < dd.items.size(); i++) keep[i] = dd.items[i].kind != DataDecl::String;
    for (const auto &r : refs)
      for (size_t d : r) keep[d] = true;
    for (size_t d = 0; d < dd.items.size(); d++)   // a table no function names is declared too, so its strings are
      if (keep[d])
        for (size_t r : decl_refs[d]) keep[r] = true;
    sink(header + render_data_decls(dd, keep, uses_dynshared, uses_printf));
    for (const auto &fn : fns)
      if (fn->recursive && live_fns.count(fn->name())) sink(fn->prototype());
    for (const std::string &name : order_of(nullptr)) {
      std::string &t = texts[text_of[name]];
      sink(t);
      sink("\n");
      std::string().swap(t);
    }
    return;
  }

  // Grouping. The entries (the kernels, in the given order; without kernels, the entry points) are partitioned greedily
  // into modules. A module holds the union of its entries' closures, the data its functions reference, and stays within
  // the budget (PTX lines of its functions, bytes of its constant data). A closure is added whole, or else the entry starts a
  // new module. A helper that two modules need is a .func in both (allowed: .func symbols are not .visible). A .global is
  // a mutable object, so it cannot be split: the entries that reach one go into one module, next to each other. A __constant__ variable (a
  // .visible .const) has a copy in each module that names it: kernels only read it, and the host writes all the copies.
  const size_t n = fns.size(), nd = dd.items.size();
  std::map<std::string, size_t> index_of;
  for (size_t k = 0; k < n; k++)
    if (!index_of.emplace(fns[k]->name(), k).second) throw Refused("function " + fns[k]->name() + " is defined twice");
  std::vector<std::vector<size_t>> callee_idx(n);
  for (size_t k = 0; k < n; k++) {
    auto it = callees.find(fns[k]->name());
    if (it != callees.end())
      for (const std::string &c : it->second) callee_idx[k].push_back(index_of.at(c));
  }
  std::vector<size_t> entries;
  if (kernels.empty()) {
    for (size_t k = 0; k < n; k++)
      if (fns[k]->kernel) entries.push_back(k);
  } else {
    std::set<size_t> seen_entry;
    for (const std::string &kn : kernels) {
      size_t k = index_of.at(kn);
      if (seen_entry.insert(k).second) entries.push_back(k);
    }
  }

  // The entries that share a .global, directly or through another entry, are a cluster: cluster[i] is the first entry of
  // entries[i]'s. The clusters keep the order of their first entries, so without a .global nothing moves.
  std::vector<size_t> cluster(entries.size());
  for (size_t i = 0; i < entries.size(); i++) cluster[i] = i;
  bool any_global = false;
  for (const DataDecl &it : dd.items) any_global = any_global || it.kind == DataDecl::Global;
  if (any_global) {
    auto root = [&](size_t i) {
      while (cluster[i] != i) i = cluster[i];
      return i;
    };
    std::vector<int> first_user(nd, -1);
    for (size_t i = 0; i < entries.size(); i++) {
      std::vector<char> reached(n, 0);
      std::vector<size_t> stack{entries[i]};
      while (!stack.empty()) {
        const size_t k = stack.back();
        stack.pop_back();
        if (reached[k]) continue;
        reached[k] = 1;
        for (size_t c : callee_idx[k]) stack.push_back(c);
        for (size_t d : refs[k]) {
          if (!dd.items[d].kind == DataDecl::Global) continue;
          if (first_user[d] < 0) {
            first_user[d] = static_cast<int>(i);
            continue;
          }
          const size_t a = root(static_cast<size_t>(first_user[d])), b = root(i);
          cluster[std::max(a, b)] = std::min(a, b);
        }
      }
    }
    for (size_t i = 0; i < entries.size(); i++) cluster[i] = root(i);
    std::vector<size_t> at(entries.size());
    for (size_t i = 0; i < at.size(); i++) at[i] = i;
    std::stable_sort(at.begin(), at.end(), [&](size_t a, size_t b) { return cluster[a] < cluster[b]; });
    std::vector<size_t> moved, moved_cluster;
    for (size_t i : at) {
      moved.push_back(entries[i]);
      moved_cluster.push_back(cluster[i]);
    }
    entries.swap(moved);
    cluster.swap(moved_cluster);
  }

  struct Group {
    std::vector<std::string> kernels;  // the IR names of the entries
    std::vector<size_t> fns;           // the functions of the module
    std::vector<size_t> data;          // the data declarations the functions reference
  };
  std::vector<Group> groups;
  std::vector<char> in_cur(n, 0), data_in(nd, 0);
  std::vector<int> owner(nd, -1);  // the module that holds a .global
  std::vector<size_t> seen(n, 0), seen_d(nd, 0);
  size_t stamp = 0, cur_lines = 0, cur_bytes = 0;
  auto start_group = [&]() {
    groups.emplace_back();
    std::fill(in_cur.begin(), in_cur.end(), 0);
    std::fill(data_in.begin(), data_in.end(), 0);
    cur_lines = 0;
    cur_bytes = 0;
  };
  struct Trial {
    std::vector<size_t> fns, data;
    size_t lines = 0, bytes = 0;
  };
  // The current module with entry e added: the functions of e's closure it does not hold, the data they reference, and the totals.
  auto trial = [&](size_t e) {
    Trial t;
    t.lines = cur_lines;
    t.bytes = cur_bytes;
    ++stamp;
    std::vector<size_t> stack{e};
    while (!stack.empty()) {
      size_t k = stack.back();
      stack.pop_back();
      if (in_cur[k] || seen[k] == stamp) continue;  // a member's closure is a member already
      seen[k] = stamp;
      t.fns.push_back(k);
      t.lines += lines[k];
      for (size_t c : callee_idx[k]) stack.push_back(c);
    }
    for (size_t k : t.fns)
      for (size_t d : refs[k]) {
        if (data_in[d] || seen_d[d] == stamp) continue;
        seen_d[d] = stamp;
        const DataDecl &it = dd.items[d];
        if (it.kind == DataDecl::Global && owner[d] != -1)
          throw Refused("global " + it.sym + " is used by kernels of two modules: the modules cannot be split");
        t.data.push_back(d);
        if (it.kind == DataDecl::String || it.kind == DataDecl::Const) t.bytes += it.bytes;
      }
    return t;
  };
  auto over = [&](const Trial &t) { return t.lines > budget->max_ptx_lines || t.bytes > budget->max_const_bytes; };
  const size_t target = std::min(budget->group_lines, budget->max_ptx_lines);
  for (size_t ei = 0; ei < entries.size(); ei++) {
    const size_t e = entries[ei];
    const bool same_module = ei > 0 && cluster[ei] == cluster[ei - 1];
    if (groups.empty()) start_group();
    Trial t = trial(e);
    if (same_module && over(t))
      throw Refused("the kernels that share device variables with " + fns[e]->name() + " need " + std::to_string(t.lines) +
                    " PTX lines and " + std::to_string(t.bytes) + " bytes of constant data in one module (budget " +
                    std::to_string(budget->max_ptx_lines) + " lines, " + std::to_string(budget->max_const_bytes) + " bytes)");
    if (!same_module && (over(t) || t.lines > target) && !groups.back().kernels.empty()) {
      start_group();
      t = trial(e);
    }
    if (over(t))
      throw Refused("kernel " + fns[e]->name() + " alone needs " + std::to_string(t.lines) + " PTX lines and " +
                    std::to_string(t.bytes) + " bytes of constant data (budget " + std::to_string(budget->max_ptx_lines) +
                    " lines, " + std::to_string(budget->max_const_bytes) + " bytes)");
    const size_t cur = groups.size() - 1;
    Group &g = groups.back();
    for (size_t k : t.fns) {
      in_cur[k] = 1;
      g.fns.push_back(k);
    }
    for (size_t d : t.data) {
      data_in[d] = 1;
      g.data.push_back(d);
      if (dd.items[d].kind == DataDecl::Global) owner[d] = static_cast<int>(cur);
    }
    g.kernels.push_back(fns[e]->name());
    cur_lines = t.lines;
    cur_bytes = t.bytes;
  }

  // a device variable that no kernel uses: the host can still write and read it
  for (size_t d = 0; d < nd; d++)
    if (dd.items[d].visible && !groups.empty() && std::none_of(groups.begin(), groups.end(), [&](const Group &g) {
          return std::find(g.data.begin(), g.data.end(), d) != g.data.end();
        }))
      groups[0].data.push_back(d);

  // The modules' texts are put together on the emit's threads, and written in their order.
  std::vector<std::string> outs(groups.size());
  parallel_for(groups.size(), g_emit_jobs, [&](size_t gi) {
    const Group &g = groups[gi];
    std::set<std::string> members;
    bool dyn = false, printf_used = false;
    for (size_t k : g.fns) {
      members.insert(fns[k]->name());
      dyn = dyn || fns[k]->uses_dynshared;
      printf_used = printf_used || fns[k]->uses_printf;
    }
    std::vector<bool> keep(nd, false);
    for (size_t d : g.data) keep[d] = true;
    std::string &out = outs[gi];
    out = header + render_data_decls(dd, keep, dyn, printf_used);
    for (size_t k : g.fns)
      if (fns[k]->recursive && live_fns.count(fns[k]->name())) out += fns[k]->prototype();
    for (const std::string &name : order_of(&members)) {
      out += texts[text_of.at(name)];
      out += "\n";
    }
  });
  for (size_t gi = 0; gi < groups.size(); gi++) {
    group_sink(gi, groups[gi].kernels, outs[gi]);
    std::string().swap(outs[gi]);
  }
}

void emit_module(const ModuleText &text, const std::string &sm, const std::vector<std::string> &kernels,
                 const std::function<void(const std::string &)> &sink) {
  emit_impl(text, sm, kernels, nullptr, sink, nullptr);
}

void emit_module_groups(const ModuleText &text, const std::string &sm, const std::vector<std::string> &kernels,
                        const GroupBudget &budget, const GroupSink &sink) {
  emit_impl(text, sm, kernels, &budget, nullptr, sink);
}
