// C++ port of scripts/cuda-rewrite.rb (the Ruby script is the reference: same names, same comments, same output).
//
// CUDA launch rewrite for nfcxx: turns the kernel launch syntax of a .cu file into a call of __nfcxx_cuda_launch
// (lib/cuda/nfcxx_cuda.h), so the EDG front end sees only C++.
//   name<<<grid, block[, shmem[, stream]]>>>(args)  ->  __nfcxx_cuda_launch(name, grid, block, shmem, stream, args)
// Usage: build/cuda-rewrite [-I DIR]... [--device [--kernels=FILE]] [--edg-launches] [--obfuscate=SEED] FILE.cu > FILE.cpp
//
// Strings are byte strings, as in Ruby on mruby: indexes are byte offsets and a position past the end reads as
// "absent" (ch() returns -1), where Ruby's s[i] returns nil.
//
// PORT STATUS: the lexical layer (this file's first section) is ported. The remaining passes are listed in
// tools/cuda-rewrite/PORTING.md; until they are ported, main() refuses with exit 2 and the driver keeps the Ruby script.

#include <algorithm>
#include <filesystem>
#include <system_error>
#include <functional>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#include <string>
#include <vector>
#include <map>

// Separates the values of a deduced parameter pack in deduce_missing_targs's result (a value never contains it).
static const char kPackSep = '\x1f';
#include <set>

namespace {

// ---- basic character helpers (Ruby: s[i], white?, ident_char?, refuse) ---------------------------------------------

// The byte at i, or -1 when i is outside the string (Ruby's nil).
int ch(const std::string &s, long i) {
  if (i < 0 || i >= (long)s.size()) return -1;
  return (unsigned char)s[(size_t)i];
}

bool white_c(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

bool ident_c(int c) {
  if (c < 0) return false;
  return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

// While the kernel instances are read from the text (main sets it), a refusal starts the rewriter again with
// --host-instances=MSG: the kernel templates' instances then all come from the host compile's symbols (g_unresolved),
// as they do for a template that is only called with deduced arguments. MSG is the refusal of a unit that cannot be
// built that way (a launch that names a kernel template), so such a unit is refused for the first reason.
char **g_retry_argv = nullptr;
bool g_host_instances = false;
std::string g_host_instances_why;

// the file that is running
std::string self_path() {
#ifdef __APPLE__
  char buf[4096];
  uint32_t n = sizeof buf;
  return _NSGetExecutablePath(buf, &n) == 0 ? std::string(buf) : std::string();
#else
  return "/proc/self/exe";
#endif
}

[[noreturn]] void refuse(const std::string &msg) {
  if (g_retry_argv) {
    std::vector<char *> args;
    for (char **a = g_retry_argv; *a; a++) args.push_back(*a);
    std::string opt = "--host-instances=" + msg;
    args.push_back(opt.data());
    args.push_back(nullptr);
    execv(self_path().c_str(), args.data());
  }
  std::fprintf(stderr, "refused: %s\n", msg.c_str());
  std::exit(3);
}

// Ruby's s.index(sub, from): the first index >= from where sub starts, or -1.
long str_index(const std::string &s, const std::string &sub, long from) {
  if (from < 0) from = 0;
  if (from > (long)s.size()) return -1;
  size_t p = s.find(sub, (size_t)from);
  return p == std::string::npos ? -1 : (long)p;
}

// The character before position i, skipping whitespace; "" at the start.
std::string text_before(const std::string &text, long i) {
  long j = i - 1;
  while (j >= 0 && white_c(ch(text, j))) j -= 1;
  return j < 0 ? std::string() : std::string(1, text[(size_t)j]);
}

// The [start, end) range of a sorted, non-overlapping list that holds position i, or nullptr. A scan asks it at
// increasing positions, so cursor only moves forward (see piece_at in the Ruby script).
struct Range { long start, end; };
const Range *piece_at(const std::vector<Range> &ranges, size_t &cursor, long i) {
  while (cursor < ranges.size() && ranges[cursor].end <= i) cursor += 1;
  if (cursor >= ranges.size()) return nullptr;
  return ranges[cursor].start <= i ? &ranges[cursor] : nullptr;
}

// ---- literals, comments and brackets (Ruby: skip_literal, matching_paren, split_config, split_top) ------------------

// If a literal or comment starts at s[i], returns the index just past it; otherwise -1 (Ruby's nil).
long skip_literal(const std::string &s, long i) {
  long n = (long)s.size();
  int c = ch(s, i);
  if (c == '/' && ch(s, i + 1) == '/') {
    long j = str_index(s, "\n", i);
    return j < 0 ? n : j;
  }
  if (c == '/' && ch(s, i + 1) == '*') {
    long j = str_index(s, "*/", i + 2);
    if (j < 0) refuse("unterminated comment");
    return j + 2;
  }
  if (c == 'R' && ch(s, i + 1) == '"' && !(i > 0 && ident_c(ch(s, i - 1)))) {
    long paren = str_index(s, "(", i + 2);
    if (paren < 0) refuse("raw string delimiter");
    std::string delim = s.substr((size_t)(i + 2), (size_t)(paren - (i + 2)));
    long close = str_index(s, ")" + delim + "\"", paren + 1);
    if (close < 0) refuse("unterminated raw string");
    return close + (long)delim.size() + 2;
  }
  // A quote after a digit is a digit separator (1'000), not a character literal.
  if (c == '\'' && i > 0 && ch(s, i - 1) >= '0' && ch(s, i - 1) <= '9') return -1;
  if (c == '"' || c == '\'') {
    long j = i + 1;
    while (j < n) {
      if (ch(s, j) == '\\') {
        j += 2;
      } else if (ch(s, j) == c) {
        return j + 1;
      } else {
        j += 1;
      }
    }
    refuse("unterminated literal");
  }
  return -1;
}

// Index of the bracket that closes the one at s[open] (which is `(`), skipping literals; -1 if none.
long matching_paren(const std::string &s, long open) {
  long depth = 0;
  long i = open;
  while (i < (long)s.size()) {
    long e = skip_literal(s, i);
    if (e >= 0) {
      i = e;
      continue;
    }
    int c = ch(s, i);
    if (c == '(' || c == '[' || c == '{') {
      depth += 1;
    } else if (c == ')' || c == ']' || c == '}') {
      depth -= 1;
      if (depth == 0) return i;
    }
    i += 1;
  }
  return -1;
}

// Ruby's String#strip: leading and trailing ASCII whitespace (space, \t, \n, \v, \f, \r) and NUL.
std::string strip(const std::string &s) {
  auto sp = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r' || c == '\0'; };
  size_t a = 0, b = s.size();
  while (a < b && sp(s[a])) a += 1;
  while (b > a && sp(s[b - 1])) b -= 1;
  return s.substr(a, b - a);
}

// Splits the launch configuration text at its top-level commas.
std::vector<std::string> split_config(const std::string &s, long from, long to) {
  std::vector<std::string> items;
  long depth = 0;
  long start = from;
  long i = from;
  while (i < to) {
    long e = skip_literal(s, i);
    if (e >= 0) {
      i = e;
      continue;
    }
    int c = ch(s, i);
    if (c == '(' || c == '[' || c == '{') {
      depth += 1;
    } else if (c == ')' || c == ']' || c == '}') {
      depth -= 1;
    } else if (c == ',' && depth == 0) {
      items.push_back(strip(s.substr((size_t)start, (size_t)(i - start))));
      start = i + 1;
    }
    i += 1;
  }
  items.push_back(strip(s.substr((size_t)start, (size_t)(to - start))));
  return items;
}

// Splits at top-level commas, counting <...> as brackets too; empty parts are dropped (Ruby: split_top).
std::vector<std::string> split_top(const std::string &s) {
  std::vector<std::string> parts;
  long depth = 0;
  long start = 0;
  long i = 0;
  while (i < (long)s.size()) {
    long e = skip_literal(s, i);
    if (e >= 0) {
      i = e;
      continue;
    }
    int c = ch(s, i);
    // `->`, `<=` and `>=` are operators, not brackets: `(const float *)x->data` must not close a bracket.
    bool two_char_op = i + 1 < (long)s.size() &&
                       ((c == '-' && ch(s, i + 1) == '>') || (c == '<' && ch(s, i + 1) == '=') ||
                        (c == '>' && ch(s, i + 1) == '='));
    if (two_char_op) {
      i += 2;
      continue;
    }
    if (c == '(' || c == '[' || c == '{' || c == '<') {
      depth += 1;
    } else if (c == ')' || c == ']' || c == '}' || (c == '>' && !(i > 0 && ch(s, i - 1) == '-'))) {
      depth -= 1;  // the > of -> (a member access) closes nothing
    } else if (c == ',' && depth == 0) {
      parts.push_back(strip(s.substr((size_t)start, (size_t)(i - start))));
      start = i + 1;
    }
    i += 1;
  }
  parts.push_back(strip(s.substr((size_t)start)));
  std::vector<std::string> kept;
  for (const auto &p : parts)
    if (!p.empty()) kept.push_back(p);
  return kept;
}

// Index of the first character c at or after from, outside comments and literals; -1 if none.
long index_code(const std::string &s, int c, long from) {
  long i = from;
  while (i < (long)s.size()) {
    long e = skip_literal(s, i);
    if (e >= 0) {
      i = e;
      continue;
    }
    if (ch(s, i) == c) return i;
    i += 1;
  }
  return -1;
}

// Ruby's sanitize: every non-identifier byte becomes "_", then each "__" becomes "_" (gsub, left to right).
std::string sanitize(const std::string &s) {
  std::string out;
  for (char c : s) out.push_back(ident_c((unsigned char)c) ? c : '_');
  std::string res;
  for (size_t i = 0; i < out.size();) {
    if (out.compare(i, 2, "__") == 0) {
      res.push_back('_');
      i += 2;
    } else {
      res.push_back(out[i]);
      i += 1;
    }
  }
  return res;
}

std::string blank_comments(const std::string &text);

// The name of the C-linkage wrapper of a template launch (Ruby: wrapper_name). The name must be the same in both passes,
// so the comments of the template arguments are blanked first: the device pass blanks every comment of its text
// (`reduce_rows_f32</*norm=*/true>` is `true` there), and the host copy's wrapper must not read the comment as a name.
// A run of spaces counts as one (a macro's `do_multiply, do_add` on continuation lines).
std::string wrapper_name(const std::string &name, const std::string &targs) {
  std::string spaced;
  for (char c : blank_comments(targs)) {
    if (white_c((unsigned char)c) && !spaced.empty() && white_c((unsigned char)spaced.back())) continue;
    spaced.push_back(white_c((unsigned char)c) ? ' ' : c);
  }
  return "__nfcxx_k_" + sanitize(name) + "_" + sanitize(strip(spaced));
}

// ---- template kernels and launches (Ruby lines 190-690) ------------------------------------------------------------

// Ruby: $expanded, $kernel_text, $sites (insertion-ordered: a Ruby Hash keeps its order).
std::string g_expanded;
bool g_has_kernel_text = false;
std::string g_kernel_text;
struct Site {
  std::string wrapper, name, targs, decl;
  std::vector<std::string> call;
};
std::vector<Site> g_sites;
std::map<std::string, size_t> g_site_index;
// Address-taken template kernel instances: (host expression, wrapper). Written to the addr file with the kernel list.
std::vector<std::pair<std::string, std::string>> g_addr_table;
// Kernel templates whose launch or address depends on an enclosing template that the unit never instantiates with
// explicit arguments (binbcast.cu's launch_bin_bcast_pack: its arguments are deduced, its pack an index sequence), so the
// text does not give their instances. Written to <kernels>.unresolved; the driver then compiles the host copy and passes
// the demangled symbols of that object back (--host-symbols=FILE), whose instances of these kernels are the unit's.
std::set<std::string> g_unresolved;
std::vector<std::string> g_host_symbols;

// Ruby slicing text[a...b] / text[a, n] with the bounds clipped to the string (a past the end gives "").
std::string sl(const std::string &s, long a, long b) {
  long n = (long)s.size();
  if (a < 0) a = 0;
  if (b > n) b = n;
  if (a >= b) return std::string();
  return s.substr((size_t)a, (size_t)(b - a));
}
std::string sl_n(const std::string &s, long a, long count) { return sl(s, a, a + count); }

// Ruby: s.split("=")[0] (the text before the first "="; the text itself when there is none).
std::string ruby_split_eq0(const std::string &s) {
  size_t p = blank_comments(s).find('=');  // not an `=` of a comment (`uint32_t phase, // 0=skeletons`)
  return p == std::string::npos ? s : s.substr(0, p);
}

// Ruby Array#join(sep).
std::string join(const std::vector<std::string> &v, const std::string &sep) {
  std::string out;
  for (size_t i = 0; i < v.size(); i++) {
    if (i) out += sep;
    out += v[i];
  }
  return out;
}

bool word_at(const std::string &s, long i, const std::string &w) {
  if (sl_n(s, i, (long)w.size()) != w) return false;
  if (i > 0 && ident_c(ch(s, i - 1))) return false;
  if (ident_c(ch(s, i + (long)w.size()))) return false;
  return true;
}

// Forward declarations of the passes that follow in the Ruby order.
std::vector<std::string> tokens_of(const std::string &s);
std::string remove_words(const std::string &s, const std::vector<std::string> &words);
std::string function_name(const std::string &text);
struct Piece {
  long st, en;
  std::string kind;   // "code", "directive", "other" (Ruby symbols)
  bool body;
};
std::vector<Piece> top_pieces(const std::string &text);
std::string member_qualifier_placeholder();  // replaced by the real member_qualifier below

// The `std::name`s a text has, each once.
static std::vector<std::string> std_names_of(const std::string &s) {
  std::vector<std::string> v;
  for (size_t p = s.find("std::"); p != std::string::npos; p = s.find("std::", p + 5)) {
    if (p > 0 && (ident_c((unsigned char)s[p - 1]) || s[p - 1] == ':')) continue;
    size_t e = p + 5;
    while (e < s.size() && ident_c((unsigned char)s[e])) e++;
    if (e == p + 5) continue;
    const std::string n = s.substr(p, e - p);
    if (std::find(v.begin(), v.end(), n) == v.end()) v.push_back(n);
  }
  return v;
}

// The minimal std::initializer_list the device unit needs for a range-for over a braced list (see the needed block).
static const char *const INIT_LIST_DEF =
    "namespace std {\n"
    "template <class T> class initializer_list {\n"
    "  const T *_p; unsigned long _n;\n"
    "public:\n"
    "  constexpr initializer_list(const T *p, unsigned long n) : _p(p), _n(n) {}\n"
    "  constexpr const T *begin() const { return _p; }\n"
    "  constexpr const T *end() const { return _p + _n; }\n"
    "  constexpr unsigned long size() const { return _n; }\n"
    "};\n"
    "}\n";

// True when the text has a range-based for whose range is a braced list: `for (` ... `:` (at its own level) followed by
// `{`. A `::` is not the range colon.
static bool has_braced_range_for(const std::string &s) {
  for (size_t p = s.find("for"); p != std::string::npos; p = s.find("for", p + 3)) {
    size_t q = p + 3;
    if (p > 0 && ident_c((unsigned char)s[p - 1])) continue;
    if (q < s.size() && ident_c((unsigned char)s[q])) continue;
    while (q < s.size() && (s[q] == ' ' || s[q] == '\t')) q++;
    if (q >= s.size() || s[q] != '(') continue;
    int depth = 0;
    for (size_t i = q; i < s.size(); i++) {
      char c = s[i];
      if (c == '(' || c == '[' || c == '{') depth++;
      else if (c == ')' || c == ']' || c == '}') { depth--; if (depth == 0) break; }
      else if (c == ':' && depth == 1 && !(i + 1 < s.size() && s[i + 1] == ':') && !(i > 0 && s[i - 1] == ':')) {
        size_t j = i + 1;
        while (j < s.size() && (s[j] == ' ' || s[j] == '\t' || s[j] == '\n')) j++;
        if (j < s.size() && s[j] == '{') return true;
      }
    }
  }
  return false;
}

// Ruby: DEVICE_QUALIFIERS (line 1521).
const std::vector<std::string> DEVICE_QUALIFIERS = {"__global__", "__device__", "__host__", "__forceinline__", "__constant__"};

// __forceinline__ in a device function's text: the prelude defines it as the always_inline attribute, which the IR's inliner
// follows (scripts/pathb-ir-opt.rb), and the front end ignores the attribute on a function that is not inline. So `inline`
// goes in front of it unless the declaration has it (EDG refuses a second one); on a lambda, which takes no specifier, the
// word goes.
std::string inline_forceinline(const std::string &text) {
  const std::string word = "__forceinline__", t = blank_comments(text);
  std::string out;
  size_t done = 0;
  for (size_t p = t.find(word); p != std::string::npos; p = t.find(word, p + word.size())) {
    const size_t e = p + word.size();
    if ((p > 0 && ident_c((unsigned char)t[p - 1])) || (e < t.size() && ident_c((unsigned char)t[e]))) continue;
    size_t b = p;
    while (b > 0 && t[b - 1] != ';' && t[b - 1] != '{' && t[b - 1] != '}' && t[b - 1] != ')' && t[b - 1] != ']') b--;
    out += text.substr(done, p - done);
    done = p;
    if (b > 0 && (t[b - 1] == ']' || t[b - 1] == ')') && strip(t.substr(b, p - b)).empty()) {
      size_t q = b;   // a lambda's `[=]` or `[=](int x)`, not an attribute's `))` or `[[...]]`
      if (t[q - 1] == ')')
        for (int depth = 0; q > 0; q--) {
          if (t[q - 1] == ')') depth++;
          if (t[q - 1] == '(' && --depth == 0) { q--; break; }
        }
      while (q > 0 && white_c((unsigned char)t[q - 1])) q--;
      if (q > 0 && t[q - 1] == ']' && !(q > 1 && t[q - 2] == ']')) {
        done = e;
        continue;
      }
    }
    bool has = false;
    for (const auto &w : tokens_of(t.substr(b, std::min(t.find('(', e), t.size()) - b)))
      has = has || w == "inline" || w == "__inline__" || w == "__inline";
    if (!has) out += "inline ";
  }
  return out + text.substr(done);
}

// The name a parameter declares: for a function pointer `void (*qf)(const float *, T *)` it is the name in `(*qf)`, not the
// last identifier of the declaration (T). Otherwise the last identifier of the declaration, as before. "" if there is none.
std::string declared_name(const std::string &part) {
  long star = str_index(part, "(*", 0);
  if (star >= 0) {
    long k = star + 2;
    while (k < (long)part.size() && white_c(ch(part, k))) k += 1;
    long e = k;
    while (e < (long)part.size() && ident_c((unsigned char)ch(part, e))) e += 1;
    if (e > k) return sl(part, k, e);
  }
  std::vector<std::string> pt = tokens_of(ruby_split_eq0(part));
  return pt.empty() ? std::string() : pt.back();
}

// Ruby kernel_template_uncached (line 202): the template header of the __global__ template named name.
struct KernelTemplate {
  std::vector<std::string> names;
  std::string params;
  bool has_pack = false;
  long pack = 0;
};
bool g_kernel_pieces_ready = false;
std::string g_kernel_pieces_for;
std::vector<Piece> g_kernel_pieces;

bool linkage_block(const std::string &t, long &open_out, long &close_out);

// The pieces of a unit that kernel_template searches: the top-level pieces, with the namespace and extern "C" blocks
// opened, so a template kernel inside `namespace { ... }` is found as the top-level one is. Offsets are into the unit.
void kernel_search_pieces(const std::string &text, long base, std::vector<Piece> &out) {
  for (const auto &pc : top_pieces(text)) {
    std::string t = sl(text, pc.st, pc.en);
    long open = 0, close = 0;
    if (pc.kind != "pp" && pc.body && linkage_block(t, open, close)) {
      kernel_search_pieces(sl(t, open + 1, close), base + pc.st + open + 1, out);
    } else {
      out.push_back(Piece{base + pc.st, base + pc.en, pc.kind, pc.body});
    }
  }
}

bool kernel_template_uncached(const std::string &name, const std::string &src, KernelTemplate &out) {
  if (!g_kernel_pieces_ready || g_kernel_pieces_for != src) {
    g_kernel_pieces.clear();
    kernel_search_pieces(src, 0, g_kernel_pieces);
    g_kernel_pieces_for = src;
    g_kernel_pieces_ready = true;
  }
  for (const auto &pc : g_kernel_pieces) {
    if (!(pc.kind == "code" && pc.body)) continue;
    std::string t = sl(src, pc.st, pc.en);
    std::vector<std::string> toks = tokens_of(t);
    bool has_global = false;
    for (const auto &x : toks) has_global = has_global || x == "__global__";
    if (!(!toks.empty() && toks.front() == "template" && has_global)) continue;
    std::string q = remove_words(t, DEVICE_QUALIFIERS);
    long lt = index_code(q, '<', 0);
    long depth = 0;
    long k = lt;
    while (k < (long)q.size()) {
      if (ch(q, k) == '<') depth += 1;
      if (ch(q, k) == '>') depth -= 1;
      if (depth == 0) break;
      k += 1;
    }
    // The name follows the template header: a function-pointer parameter's `(` inside the header is not the name's.
    if (function_name(sl(q, k + 1, (long)q.size())) != name) continue;
    std::vector<std::string> parts = split_top(sl(q, lt + 1, k));
    std::vector<std::string> names;
    bool pack_found = false;
    long pack = 0;
    for (size_t idx = 0; idx < parts.size(); idx++) {
      std::vector<std::string> pt = tokens_of(ruby_split_eq0(parts[idx]));
      std::string dn = declared_name(parts[idx]);
      if (!dn.empty()) names.push_back(dn);
      if (!pack_found && parts[idx].find("...") != std::string::npos) {
        pack_found = true;
        pack = (long)idx;
      }
    }
    long open = index_code(q, '(', k);
    long close = matching_paren(q, open);
    if (close < 0) refuse("unterminated parameter list for " + name);
    out.names = names;
    out.params = sl(q, open + 1, close);
    out.has_pack = pack_found;
    out.pack = pack;
    return true;
  }
  return false;
}

// Ruby kernel_template (line 192): memoized per unit. The memo is keyed by the unit's identity (the same unit string
// object); here the unit is the g_kernel_text or g_expanded string, compared by value.
std::map<std::string, KernelTemplate> g_kernel_memo;
std::map<std::string, bool> g_kernel_memo_found;
std::string g_kernel_memo_for;
bool g_kernel_memo_valid = false;

bool kernel_template(const std::string &name, KernelTemplate &out) {
  const std::string &src = g_has_kernel_text ? g_kernel_text : g_expanded;
  if (!g_kernel_memo_valid || g_kernel_memo_for != src) {
    g_kernel_memo.clear();
    g_kernel_memo_found.clear();
    g_kernel_memo_for = src;
    g_kernel_memo_valid = true;
  }
  auto it = g_kernel_memo_found.find(name);
  if (it != g_kernel_memo_found.end()) {
    if (it->second) out = g_kernel_memo[name];
    return it->second;
  }
  bool found = kernel_template_uncached(name, src, out);
  g_kernel_memo_found[name] = found;
  if (found) g_kernel_memo[name] = out;
  return found;
}

// Ruby substitute (line 238): replaces the template parameter names in the parameter list by the explicit arguments.
std::string substitute(const std::string &text, const std::vector<std::string> &names,
                       const std::vector<std::string> &args, bool has_pack, long pack) {
  // Each name maps to a list of replacement texts (Ruby: map[n] is a String or an Array).
  std::map<std::string, std::vector<std::string>> map;
  if (!has_pack) {
    for (size_t idx = 0; idx < names.size(); idx++)
      map[names[idx]] = {idx < args.size() ? args[idx] : std::string()};
  } else {
    long size = (long)args.size() - ((long)names.size() - 1);
    for (size_t idx = 0; idx < names.size(); idx++) {
      long ii = (long)idx;
      if (ii < pack) {
        map[names[idx]] = {args[idx]};
      } else if (ii == pack) {
        std::vector<std::string> v;
        for (long q = 0; q < size && pack + q < (long)args.size(); q++) v.push_back(args[(size_t)(pack + q)]);
        map[names[idx]] = v;
      } else {
        long at = ii - 1 + size;
        map[names[idx]] = {at >= 0 && at < (long)args.size() ? args[(size_t)at] : std::string()};
      }
    }
  }
  std::string out;
  long i = 0;
  long n = (long)text.size();
  while (i < n) {
    long e = skip_literal(text, i);
    if (e >= 0) {
      out += sl(text, i, e);
      i = e;
      continue;
    }
    if (ident_c(ch(text, i)) && !(ch(text, i) >= '0' && ch(text, i) <= '9')) {
      long j = i;
      while (j < n && ident_c(ch(text, j))) j += 1;
      std::string w = sl(text, i, j);
      if (has_pack && pack < (long)names.size() && names[(size_t)pack] == w && map.count(w)) {
        long k = j;
        while (k < n && white_c(ch(text, k))) k += 1;
        if (sl_n(text, k, 3) != "...") refuse("parameter pack " + w + " used without ...");
        const auto &vals = map[w];
        for (size_t q = 0; q < vals.size(); q++) {
          if (q) out += ", ";
          out += vals[q];
        }
        i = k + 3;
        continue;
      }
      auto it = map.find(w);
      if (it != map.end()) {
        // Ruby: an Array value prints its first element (v[0].to_s); nil (an empty pack) prints "".
        out += it->second.empty() ? std::string() : it->second.front();
      } else {
        out += w;
      }
      i = j;
    } else {
      out.push_back(text[(size_t)i]);
      i += 1;
    }
  }
  return out;
}

// A parameter whose name is only a comment (`int64_t /*ne10*/`, concat.cu) takes the comment's identifier as its name,
// so the wrapper can pass it on. A comment that is not a single identifier is left as it is.
std::string name_comment_params(const std::string &s) {
  std::string out;
  for (size_t i = 0; i < s.size();) {
    if (s.compare(i, 2, "/*") == 0) {
      size_t e = s.find("*/", i + 2);
      if (e != std::string::npos) {
        std::string inner = s.substr(i + 2, e - i - 2);
        bool ident = !inner.empty() && !(inner[0] >= '0' && inner[0] <= '9');
        for (char c : inner)
          if (!ident_c((unsigned char)c)) ident = false;
        if (ident) {
          out += " " + inner;
          i = e + 2;
          continue;
        }
      }
    }
    out.push_back(s[i]);
    i += 1;
  }
  return out;
}

std::string blank_comments(const std::string &text);

// A kernel's function parameter pack (binbcast.cu's `const src1_ptrs... src1s`), one parameter per element of the
// template argument pack: `float const* const src1s__0, float const* const src1s__1`. A cv-qualifier in front of the
// pack goes after the element (`const` + `float const*` is not a type). substitute then has no pack left to expand
// here: it would give the elements one name, the last.
std::string expand_param_pack(const std::string &params, const KernelTemplate &kt, const std::vector<std::string> &args) {
  if (!kt.has_pack || kt.pack < 0 || kt.pack >= (long)kt.names.size()) return params;
  const std::string &pk = kt.names[(size_t)kt.pack];
  long np = (long)args.size() - ((long)kt.names.size() - 1);
  std::string out;
  bool changed = false;
  for (const auto &part : split_top(params)) {
    std::string p = strip(part);
    long at = -1, dots = -1;
    for (long i = str_index(p, pk, 0); i >= 0; i = str_index(p, pk, i + 1)) {
      if (i > 0 && ident_c(ch(p, i - 1))) continue;
      long k = i + (long)pk.size();
      if (k < (long)p.size() && ident_c(ch(p, k))) continue;
      while (k < (long)p.size() && white_c(ch(p, k))) k++;
      if (sl_n(p, k, 3) == "...") { at = i; dots = k; break; }
    }
    if (at < 0) {
      out += (out.empty() ? "" : ", ") + p;
      continue;
    }
    changed = true;
    std::string prefix = strip(sl(p, 0, at));
    std::string decl = strip(sl(p, dots + 3, (long)p.size()));
    bool cv_only = true;
    for (const auto &t : tokens_of(prefix))
      if (t != "const" && t != "volatile") cv_only = false;
    for (long q = 0; q < np; q++) {
      const std::string &elem = args[(size_t)(kt.pack + q)];
      std::string ty = cv_only ? elem + (prefix.empty() ? "" : " " + prefix) : prefix + " " + elem;
      out += (out.empty() ? "" : ", ") + ty + (decl.empty() ? "" : " " + decl + "__" + std::to_string(q));
    }
  }
  return changed ? out : params;
}

// Ruby template_site (line 288): the wrapper of a template launch. Registers it in g_sites.
std::string template_site(const std::string &name, const std::string &targs) {
  KernelTemplate kt;
  if (!kernel_template(name, kt)) refuse("template kernel " + name + ": no __global__ template of that name in the source");
  std::vector<std::string> args = split_top(targs);
  bool bad = kt.has_pack ? (long)args.size() < (long)kt.names.size() - 1 : args.size() != kt.names.size();
  if (bad) refuse("template kernel " + name + "<" + targs + ">: explicit arguments must give every template parameter");
  std::string decl = name_comment_params(substitute(expand_param_pack(kt.params, kt, args), kt.names, args, kt.has_pack, kt.pack));
  std::vector<std::string> call;
  std::string plain;  // the wrapper's parameters without their defaults: the stub and the definition both spell them
  for (const auto &part : split_top(decl)) {
    std::vector<std::string> pt = tokens_of(ruby_split_eq0(part));
    if (pt.empty()) refuse("template kernel " + name + ": unnamed parameter " + part);
    call.push_back(declared_name(part));
    plain += (plain.empty() ? "" : ", ") + strip(ruby_split_eq0(part));
  }
  // The wrapper's name is made from the arguments without their comments: the device unit has its comments blanked
  // (`reduce_rows_f32</*norm=*/false>` is `reduce_rows_f32_false` there), and the host copy must name the same wrapper.
  decl = plain;
  std::string w = wrapper_name(name, strip(blank_comments(targs)));
  if (!g_site_index.count(w)) {
    g_site_index[w] = g_sites.size();
    g_sites.push_back(Site{w, name, targs, decl, call});
  }
  return w;
}


// Ruby angle_index (line 323): every code `<` of the text, with its matching `>` (or -1), indexed once per text.
std::map<long, long> g_angle_index;
const std::string *g_angle_index_for = nullptr;
std::string g_angle_index_text;

const std::map<long, long> &angle_index(const std::string &s) {
  if (g_angle_index_for && g_angle_index_text == s) return g_angle_index;
  std::map<long, long> idx;
  std::vector<long> stack;
  long k = 0;
  long n = (long)s.size();
  while (k < n) {
    long e = skip_literal(s, k);
    if (e >= 0) {
      k = e;
      continue;
    }
    if (ch(s, k) == '<') {
      idx[k] = -1;
      stack.push_back(k);
    } else if (ch(s, k) == '>' && !stack.empty()) {
      idx[stack.back()] = k;
      stack.pop_back();
    }
    k += 1;
  }
  g_angle_index = idx;
  g_angle_index_text = s;
  g_angle_index_for = &g_angle_index_text;
  return g_angle_index;
}

// Ruby matching_angle (line 347): the `>` closing the `<` at open, or -1 (nil).
long matching_angle(const std::string &s, long open) {
  if ((long)s.size() >= 4000) {
    const auto &idx = angle_index(s);
    auto it = idx.find(open);
    if (it != idx.end()) return it->second;
  }
  long depth = 0;
  long k = open;
  long n = (long)s.size();
  while (k < n) {
    long e = skip_literal(s, k);
    if (e >= 0) {
      k = e;
      continue;
    }
    if (ch(s, k) == '<') depth += 1;
    if (ch(s, k) == '>') {
      depth -= 1;
      if (depth == 0) return k;
    }
    k += 1;
  }
  return -1;
}

// The template arguments of the host compile's instances of kernel template name, read from the demangled symbols of
// the host object (--host-symbols, `nm -C`): `void _INTERNAL_12_binbcast_cpp_1bc382ed::k_bin_bcast<&_INTERNAL_12_..
// ::op_add, float, float, float, float const*>(...)` gives `&op_add, float, float, float, float const*`. The names of
// the unit's internal namespace (EDG's _INTERNAL_ prefix, an anonymous namespace) are dropped: the expressions are
// written at the end of the host copy and in the device unit, at file scope.
std::vector<std::string> host_instances(const std::string &name) {
  std::vector<std::string> out;
  for (const auto &raw : g_host_symbols) {
    std::string line;
    for (size_t i = 0; i < raw.size();) {
      if (raw.compare(i, 10, "_INTERNAL_") == 0) {
        size_t e = raw.find("::", i);
        if (e != std::string::npos) { i = e + 2; continue; }
      }
      if (raw.compare(i, 23, "(anonymous namespace)::") == 0) { i += 23; continue; }
      line.push_back(raw[i]);
      i++;
    }
    for (size_t at = line.find(name + "<"); at != std::string::npos; at = line.find(name + "<", at + 1)) {
      if (at > 0 && (ident_c((unsigned char)line[at - 1]))) continue;
      long open = (long)(at + name.size());
      long close = matching_angle(line, open);
      // the kernel itself (its parameter list follows), not a template argument that names it
      if (close < 0 || close + 1 >= (long)line.size() || line[(size_t)close + 1] != '(') continue;
      std::string targs = strip(line.substr((size_t)open + 1, (size_t)(close - open - 1)));
      if (std::find(out.begin(), out.end(), targs) == out.end()) out.push_back(targs);
      break;
    }
  }
  return out;
}

// Ruby directive_spans (line 372): [start, end) of each directive, continuation lines included.
std::vector<std::pair<long, long>> directive_spans(const std::string &text) {
  std::vector<std::pair<long, long>> spans;
  long n = (long)text.size();
  long i = 0;
  bool bol = true;
  while (i < n) {
    if (bol) {
      long j = i;
      while (j < n && (text[(size_t)j] == ' ' || text[(size_t)j] == '\t')) j += 1;
      if (j < n && text[(size_t)j] == '#') {
        long k = j;
        while (true) {
          long nl = str_index(text, "\n", k);
          if (nl < 0) nl = n;
          if (nl < n && nl > 0 && text[(size_t)(nl - 1)] == '\\') {
            k = nl + 1;
          } else {
            k = nl;
            break;
          }
        }
        spans.push_back({i, k});
        i = k;
        bol = false;
        continue;
      }
    }
    bol = (ch(text, i) == '\n');
    i += 1;
  }
  return spans;
}

// Ruby directive_ends (line 406): start index => end index.
std::map<long, long> directive_ends(const std::string &text) {
  std::map<long, long> out;
  for (const auto &sp : directive_spans(text)) out[sp.first] = sp.second;
  return out;
}

// Ruby local_constant_visible (line 415): the value of the nearest visible local constant `name = VALUE` before pos.
bool local_constant_visible(const std::string &text, long pos, const std::string &name, std::string &value);

// Ruby int_expr_value (line 440): a recursive-descent reader of integer expressions over literals and local constants.
bool int_expr_value(const std::string &text, long pos, const std::string &s, long &value, int depth = 0);
// The key of a non-integer template argument: its value when the constant evaluator reads it, else its text.
std::string constant_key(const std::string &text, long pos, const std::string &arg);

// Ruby resolve_local_constants (line 517): replaces the names of local constants in a launch's template arguments.
std::string resolve_local_constants(const std::string &text, const std::string &targs, long pos);


// 1-based line number of position pos: the newlines before pos, plus one (Ruby: text[0...pos].count("\n") + 1).
long line_of(const std::string &text, long pos) {
  long n = 1;
  for (long i = 0; i < pos && i < (long)text.size(); i++)
    if (text[(size_t)i] == '\n') n++;
  return n;
}

// Ruby local_constant (line 685): the value of a local constant `T name = VALUE;` before pos, in the body at open.
bool local_constant(const std::string &text, long open, long pos, const std::string &name, std::string &value) {
  std::string seg = sl(text, open, pos);
  bool found = false;
  long i = 0;
  while (true) {
    long k = str_index(seg, name, i);
    if (k < 0) break;
    long e = k + (long)name.size();
    i = e;
    if ((k > 0 && ident_c(ch(seg, k - 1))) || (e < (long)seg.size() && ident_c(ch(seg, e)))) continue;
    long b = k - 1;
    while (b >= 0 && white_c(ch(seg, b))) b -= 1;
    if (!(b >= 0 && ident_c(ch(seg, b)))) continue;
    long a = e;
    while (a < (long)seg.size() && white_c(ch(seg, a))) a += 1;
    if (!(ch(seg, a) == '=' && ch(seg, a + 1) != '=')) continue;
    long semi = str_index(seg, ";", a);
    if (semi < 0) continue;
    found = true;
    value = strip(sl(seg, a + 1, semi));
  }
  return found;
}

// Ruby member_qualifier (line 707): `Q<args>::member` in a header; false when none.
struct MemberQualifier {
  std::string name;
  std::vector<std::string> args;
};
bool member_qualifier(const std::string &header, MemberQualifier &out) {
  long cc = str_index(header, "::", 0);
  if (cc < 0) return false;
  std::string before = header.substr(0, (size_t)cc);
  // Ruby rstrip: trailing ASCII whitespace.
  while (!before.empty() && (before.back() == ' ' || before.back() == '\t' || before.back() == '\n' ||
                             before.back() == '\r' || before.back() == '\v' || before.back() == '\f' || before.back() == '\0'))
    before.pop_back();
  if (before.empty() || before.back() != '>') return false;
  long open = (long)before.size() - 1;
  long depth = 0;
  while (open >= 0) {
    if (ch(before, open) == '>') depth += 1;
    if (ch(before, open) == '<') depth -= 1;
    if (depth == 0) break;
    open -= 1;
  }
  if (open < 0) return false;
  long name_start = open;
  while (name_start > 0 && ident_c(ch(before, name_start - 1))) name_start -= 1;
  std::string name = sl(before, name_start, open);
  if (name.empty()) return false;
  out.name = name;
  out.args = split_top(sl(before, open + 1, (long)before.size() - 1));
  return true;
}

// Ruby member_instances (line 730): the explicit instantiations of the class template, mapped onto the member
// template's names (one list per instance, in the member's parameter order).
struct OuterTemplate {
  long st = 0, open = 0;
  long line = 0;  // Ruby: outer[:line] (set by dependent_launches)
  std::vector<std::string> names;
  std::vector<std::string> decls;
  std::string fname;
  bool has_qual = false;
  MemberQualifier qual;
  bool has_pack = false;
  long pack = 0;
  long parts = -1;  // the number of function parameters of this overload (-1: unknown)
  long min_parts = -1;  // the parameters without a default value: the fewest arguments a call passes
};

// An `if constexpr` branch enclosing a position: its condition text, and whether the position is in its else.
struct CxBranch {
  std::string cond;
  bool negated;
};

std::vector<CxBranch> enclosing_constexpr_branches(const std::string &code, long body_open, long pos);
int guards_taken(const std::string &text, long pos, const OuterTemplate &outer, const std::vector<std::string> &inst,
                 const std::vector<CxBranch> &guards, std::string &why);

// The text with its directives blanked (same length): the code the explicit calls of a template are read from.
std::string code_without_directives(const std::string &text) {
  std::string code = text;
  for (const auto &d : directive_ends(text))
    for (long k = d.first; k < d.second && k < (long)code.size(); k++)
      if (code[(size_t)k] != '\n') code[(size_t)k] = ' ';
  return code;
}

std::vector<std::vector<std::string>> member_instances(const OuterTemplate &outer, const std::string &text) {
  const MemberQualifier &q = outer.qual;
  std::vector<std::vector<std::string>> raw;
  long i = 0;
  long n = (long)text.size();
  while (i < n) {
    long e = skip_literal(text, i);
    if (e >= 0) {
      i = e;
      continue;
    }
    if (word_at(text, i, "template")) {
      long k = i + 8;
      while (k < n && white_c(ch(text, k))) k += 1;
      if (word_at(text, k, "class") || word_at(text, k, "struct")) {
        k += (sl_n(text, k, 5) == "class" ? 5 : 6);
        while (k < n && white_c(ch(text, k))) k += 1;
        if (word_at(text, k, q.name)) {
          k += (long)q.name.size();
          while (k < n && white_c(ch(text, k))) k += 1;
          if (ch(text, k) == '<') {
            long close = matching_angle(text, k);
            if (close >= 0) raw.push_back(split_top(sl(text, k + 1, close)));
          }
        }
      }
    }
    i += 1;
  }
  std::vector<std::vector<std::string>> out;
  for (const auto &args : raw) {
    if (args.size() != q.args.size())
      refuse("member template " + outer.fname + ": the class instance " + q.name + "<" + join(args, ", ") +
             "> does not give all its arguments");
    std::vector<std::string> one;
    for (const auto &nm : outer.names) {
      long k = -1;
      for (size_t x = 0; x < q.args.size(); x++)
        if (q.args[x] == nm) {
          k = (long)x;
          break;
        }
      if (k < 0) refuse("member template " + outer.fname + ": its parameter " + nm + " is not a parameter of " + q.name);
      one.push_back(args[(size_t)k]);
    }
    if (std::find(out.begin(), out.end(), one) == out.end()) out.push_back(one);  // Ruby uniq
  }
  return out;
}

// Ruby call_sites (line 770): the explicit template-argument lists of the calls of template function name, indexed
// once per text. Each entry is { targs, position }.
struct CallSite {
  std::vector<std::string> targs;  // unused for the text form (see call_sites)
  std::string text_targs;
  long pos;
};
std::map<std::string, std::vector<std::pair<std::string, long>>> g_call_index;
std::string g_call_index_text;
bool g_call_index_ready = false;

const std::vector<std::pair<std::string, long>> &call_sites(const std::string &text, const std::string &name) {
  static const std::vector<std::pair<std::string, long>> none;
  if (!g_call_index_ready || g_call_index_text != text) {
    std::map<std::string, std::vector<std::pair<std::string, long>>> index;
    // Directives are not code: a #define's body names its parameters (DECL_MMQ_CASE(type)), which are not calls.
    std::vector<Range> pp;
    for (const auto &pc : top_pieces(text))
      if (pc.kind == "pp") pp.push_back(Range{pc.st, pc.en});
    size_t pp_cursor = 0;
    long i = 0;
    long n = (long)text.size();
    while (i < n) {
      long e = skip_literal(text, i);
      if (e >= 0) {
        i = e;
        continue;
      }
      if (const Range *hit = piece_at(pp, pp_cursor, i)) {
        i = hit->end;
        continue;
      }
      if (ident_c(ch(text, i)) && !(i > 0 && ident_c(ch(text, i - 1))) && !(ch(text, i) >= '0' && ch(text, i) <= '9')) {
        long j = i;
        while (j < n && ident_c(ch(text, j))) j += 1;
        std::string id = sl(text, i, j);
        long k = j;
        while (k < n && white_c(ch(text, k))) k += 1;
        if (ch(text, k) == '<') {
          long close = matching_angle(text, k);
          if (close >= 0) {
            long m = close + 1;
            while (m < n && white_c(ch(text, m))) m += 1;
            if (ch(text, m) == '(') index[id].push_back({strip(sl(text, k + 1, close)), i});
          }
        }
        i = j;
        continue;
      }
      i += 1;
    }
    g_call_index = index;
    g_call_index_text = text;
    g_call_index_ready = true;
  }
  auto it = g_call_index.find(name);
  return it != g_call_index.end() ? it->second : none;
}

// Ruby DECL_WORDS (line 817).
const std::vector<std::string> DECL_WORDS = {"void", "static", "inline", "int", "float", "double", "bool", "size_t",
                                             "unsigned", "long", "char", "short", "template", "__device__", "__host__",
                                             "__global__", "__forceinline__", "constexpr", "auto"};

// Ruby plain_call_sites (line 819): the unqualified calls name(args) of a template function, as {args, position}.
// Whether the unit names template function outer.fname outside its own head, followed by `<` or `(`: a call, which
// the host compile instantiates, though its arguments may be deduced or dependent. A template the unit only defines
// (fattn-tile.cuh's launch functions, instantiated by the template-instances units) is not called here.
bool called_in_unit(const std::string &text, const OuterTemplate &outer) {
  const std::string &name = outer.fname;
  for (long p = str_index(text, name, 0); p >= 0; p = str_index(text, name, p + 1)) {
    if (p >= outer.st && p < outer.open) continue;
    if (p > 0 && ident_c(ch(text, p - 1))) continue;
    long k = p + (long)name.size();
    if (k < (long)text.size() && ident_c(ch(text, k))) continue;
    while (k < (long)text.size() && white_c(ch(text, k))) k++;
    if (k < (long)text.size() && (ch(text, k) == '<' || ch(text, k) == '(')) return true;
  }
  return false;
}

std::vector<std::pair<std::vector<std::string>, long>> plain_call_sites(const std::string &text, const std::string &name) {
  std::vector<std::pair<std::vector<std::string>, long>> out;
  std::vector<Range> pp;
  for (const auto &pc : top_pieces(text))
    if (pc.kind == "pp") pp.push_back(Range{pc.st, pc.en});
  size_t pp_cursor = 0;
  long i = 0;
  long n = (long)text.size();
  long nl = (long)name.size();
  while (i < n) {
    long e = skip_literal(text, i);
    if (e >= 0) {
      i = e;
      continue;
    }
    if (const Range *hit = piece_at(pp, pp_cursor, i)) {
      i = hit->end;
      continue;
    }
    // A qualified call (`cg::reduce(...)`) or a member call (`x.reduce(...)`) names another function.
    bool qualified = (i >= 2 && sl_n(text, i - 2, 2) == "::") || (i >= 1 && ch(text, i - 1) == '.') ||
                     (i >= 2 && sl_n(text, i - 2, 2) == "->");
    if (sl_n(text, i, nl) == name && !qualified && !(i > 0 && ident_c(ch(text, i - 1))) &&
        !ident_c(ch(text, i + nl) < 0 ? ' ' : ch(text, i + nl))) {
      long k = i + nl;
      while (k < n && white_c(ch(text, k))) k += 1;
      if (ch(text, k) == '(') {
        long close = matching_paren(text, k);
        if (close >= 0) {
          long after = close + 1;
          while (after < n && white_c(ch(text, after))) after += 1;
          long b = i - 1;
          while (b >= 0 && white_c(ch(text, b))) b -= 1;
          long e2 = b;
          while (b >= 0 && ident_c(ch(text, b))) b -= 1;
          std::string prev = sl(text, b + 1, e2 + 1);
          bool is_decl = std::find(DECL_WORDS.begin(), DECL_WORDS.end(), prev) != DECL_WORDS.end() ||
                         ch(text, after) == '{';
          if (!is_decl) out.push_back({split_top(sl(text, k + 1, close)), i});
        }
      }
    }
    i += 1;
  }
  return out;
}

// Ruby caller_arg_type (line 860): the type of a call argument in the caller.
std::vector<std::string> argument_type(const std::string &text, long pos, const std::string &arg, const std::string &nm);
std::vector<std::string> type_tokens(const std::string &s);
std::vector<std::string> caller_arg_type(const std::string &text, long pos, const std::string &arg, const std::string &name) {
  std::string a = strip(arg);
  if (!a.empty() && a[0] == '(') {
    long close = matching_paren(a, 0);
    if (close >= 0 && close + 1 < (long)a.size()) {
      std::string rest = strip(sl(a, close + 1, (long)a.size()));
      if (!rest.empty() && ident_c(ch(rest, 0))) return type_tokens(sl(a, 1, close));
    }
  }
  return argument_type(text, pos, a, name);
}

// Ruby template_head_of (line 872): the parameter names and parts of a template function's definition.
struct TemplateHead {
  std::vector<std::string> names;
  std::vector<std::string> parts;
  long pos = 0;
  long pack = -1;  // the index of the parameter pack among the template parameters (`int... Ns`), or -1
};
bool template_head_of(const std::string &text, const std::string &name, TemplateHead &out);

// Ruby deduce_call_targs (line 889): the explicit template arguments of a call, deduced from its arguments' types.
// Returns false when the template is unknown (Ruby nil).
bool deduce_call_targs(const std::string &text, const std::string &name, long pos,
                       const std::vector<std::string> &args, std::vector<std::string> &out);

bool enclosing_block(const std::string &s, long pos, long &open_out, long &close_out);

// Ruby identity memo (`equal?`): the cache is valid for the same string object (address and size).
struct IdentKey {
  const std::string *obj = nullptr;
  size_t size = 0;
  bool is(const std::string &s) const { return obj == &s && size == s.size(); }
  void set(const std::string &s) { obj = &s; size = s.size(); }
};

// Ruby template_bodies (line 617) entries: { open, close, tmpl } where tmpl is the template header.
struct TmplHeader {
  long st = 0, lt = 0, close = 0;
};
struct TemplateBody {
  long open = 0, close = 0;
  TmplHeader tmpl;
};
IdentKey g_template_bodies_key;
std::vector<TemplateBody> g_template_bodies;

// Ruby matching_brace (line 595).
long matching_brace(const std::string &s, long open) {
  long depth = 0;
  long i = open;
  long n = (long)s.size();
  while (i < n) {
    long e = skip_literal(s, i);
    if (e >= 0) {
      i = e;
      continue;
    }
    if (ch(s, i) == '{') depth += 1;
    if (ch(s, i) == '}') {
      depth -= 1;
      if (depth == 0) return i;
    }
    i += 1;
  }
  return -1;
}

// Ruby template_bodies (line 617): each `{` whose header starts with `template <...>`, with its body's braces.
const std::vector<TemplateBody> &template_bodies(const std::string &text) {
  if (g_template_bodies_key.is(text)) return g_template_bodies;
  std::vector<TemplateBody> out;
  struct Frame {
    long hs;
    long open;
    bool has_tmpl;
    TmplHeader tmpl;
  };
  std::vector<Frame> stack;
  stack.push_back(Frame{0, 0, false, TmplHeader()});
  long i = 0;
  long n = (long)text.size();
  while (i < n) {
    long e = skip_literal(text, i);
    if (e >= 0) {
      i = e;
      continue;
    }
    int c = ch(text, i);
    if (c == '{') {
      // the header's last `template <`: a comment, a preprocessor line or a declaration may come before it
      bool has_tmpl = false;
      TmplHeader tmpl;
      long k = stack.back().hs;
      while (k < i) {
        long e2 = skip_literal(text, k);
        if (e2 >= 0) {
          k = e2;
          continue;
        }
        if (word_at(text, k, "template")) {
          long lt = index_code(text, '<', k + 8);
          if (lt >= 0 && lt < i && strip(sl(text, k + 8, lt)).empty()) {
            long close = matching_angle(text, lt);
            if (close >= 0 && close < i) {
              has_tmpl = true;
              tmpl = TmplHeader{k, lt, close};
            }
          }
        }
        k += 1;
      }
      stack.push_back(Frame{i + 1, i, has_tmpl, tmpl});
    } else if (c == '}') {
      Frame frame = stack.size() > 1 ? stack.back() : stack.back();
      if (stack.size() > 1) stack.pop_back();
      if (frame.has_tmpl) out.push_back(TemplateBody{frame.open, i, frame.tmpl});
      stack.back().hs = i + 1;
    } else if (c == ';') {
      stack.back().hs = i + 1;
    }
    i += 1;
  }
  g_template_bodies = out;
  g_template_bodies_key.set(text);
  return g_template_bodies;
}

// Ruby enclosing_template (line 665): the innermost template body holding pos, as the function template's facts.
bool enclosing_template(const std::string &text, long pos, OuterTemplate &out) {
  const auto &all = template_bodies(text);
  const TemplateBody *best = nullptr;
  for (const auto &tb : all)
    if (tb.open < pos && pos < tb.close && (!best || tb.open > best->open)) best = &tb;  // max_by: first max wins
  if (!best) return false;
  TmplHeader t = best->tmpl;
  std::vector<std::string> params = split_top(sl(text, t.lt + 1, t.close));
  // `template<>` is an explicit specialization: a concrete function, not a template whose instances are computed. Its
  // calls are ordinary call sites (set-rows' specializations call the primary template with concrete types); treating
  // it as an outer template loops back to the same name and refuses a dependent launch that is not a cycle.
  if (params.empty() || (params.size() == 1 && strip(params[0]).empty())) return false;
  // One parameter pack is allowed (`int... Ns`): its index is recorded; its values come from the explicit calls.
  std::vector<long> packs;
  for (size_t k = 0; k < params.size(); k++)
    if (params[k].find("...") != std::string::npos) packs.push_back((long)k);
  if (packs.size() > 1)
    refuse("template with " + std::to_string(packs.size()) + " parameter packs (at line " +
           std::to_string(line_of(text, pos)) + "): one is supported");
  std::vector<std::string> decls, names;
  for (const auto &pr : params) {
    std::string d = strip(ruby_split_eq0(pr));
    decls.push_back(d);
    // A function-pointer parameter `void (*name)(...)` is named by its `(*name)`, not by its last token.
    names.push_back(declared_name(d));
  }
  std::string header = sl(text, t.close + 1, best->open);
  out = OuterTemplate();
  out.st = t.st;
  out.names = names;
  out.decls = decls;
  out.fname = function_name(header);
  out.has_qual = member_qualifier(header, out.qual);
  out.open = best->open;
  out.has_pack = !packs.empty();
  out.pack = packs.empty() ? 0 : packs.front();
  long hp = str_index(header, "(", 0);
  long he = hp < 0 ? -1 : matching_paren(header, hp);
  if (he > hp) {
    std::vector<std::string> params = split_top(sl(header, hp + 1, he));
    out.parts = (long)params.size();
    // A parameter with a default value has a top-level '=' after its name (the defaults here are literals and names).
    out.min_parts = 0;
    for (const auto &p : params)
      if (str_index(p, "=", 0) < 0) out.min_parts += 1;
  }
  return true;
}

// Ruby dependent_on_template (line 311): the parameter name the template arguments use, when the launch is inside a
// template body; false (Ruby nil) otherwise.
bool dependent_on_template(const std::string &text, long i, const std::string &targs, std::string &name) {
  const TemplateBody *best = nullptr;
  for (const auto &tb : template_bodies(text))
    if (tb.open < i && i < tb.close && (!best || tb.open > best->open)) best = &tb;
  if (!best) return false;
  TmplHeader t = best->tmpl;
  std::vector<std::string> names;
  for (const auto &pr : split_top(sl(text, t.lt + 1, t.close))) {
    std::string dn = declared_name(pr);
    if (!dn.empty()) names.push_back(dn);
  }
  std::vector<std::string> used = tokens_of(targs);
  for (const auto &nm : names)
    if (std::find(used.begin(), used.end(), nm) != used.end()) {
      name = nm;
      return true;
    }
  return false;
}

// Ruby int_expr_value (line 440): an integer expression of literals, `+ - * / %`, parentheses and visible local
// constants. Recursive descent over the tokens (no eval). Returns false when it is not one (Ruby nil).
bool int_expr_value(const std::string &text, long pos, const std::string &s, long &value, int depth) {
  if (depth > 8) return false;
  struct Tok {
    int kind;  // 0 = num, 1 = id, 2 = op
    std::string text;
  };
  std::vector<Tok> toks;
  long i = 0;
  long n = (long)s.size();
  while (i < n) {
    int c = ch(s, i);
    if (white_c(c)) {
      i += 1;
    } else if ((c >= '0' && c <= '9') || ident_c(c)) {
      long j = i;
      while (j < n && ident_c(ch(s, j))) j += 1;
      toks.push_back(Tok{(c >= '0' && c <= '9') ? 0 : 1, sl(s, i, j)});
      i = j;
    } else if (std::string("+-*/%()?:").find((char)c) != std::string::npos) {
      toks.push_back(Tok{2, std::string(1, (char)c)});
      i += 1;
    } else if (c == '<' || c == '>' || c == '=' || c == '!') {
      // Comparisons: < <= > >= == != (a lone '=' is an assignment, not an expression).
      bool two = i + 1 < n && ch(s, i + 1) == '=';
      std::string op = two ? s.substr((size_t)i, 2) : std::string(1, (char)c);
      if (op == "=") return false;
      toks.push_back(Tok{2, op});
      i += (long)op.size();
    } else {
      return false;
    }
  }
  if (toks.empty()) return false;
  size_t p = 0;
  bool ok = true;
  // Recursive descent: expr = term (('+'|'-') term)*; term = factor (('*'|'/'|'%') factor)*; factor as in Ruby.
  std::function<bool(long &)> expr, factor;
  std::function<bool(long &)> term;
  term = [&](long &out) -> bool {
    long v;
    if (!factor(v)) return false;
    while (p < toks.size() && toks[p].kind == 2 && std::string("*/%").find(toks[p].text) != std::string::npos) {
      std::string op = toks[p].text;
      p += 1;
      long r;
      if (!factor(r)) return false;
      if (op != "*" && r == 0) return false;
      if (op == "*") v = v * r;
      else if (op == "/") v = v / r;
      else v = v % r;
    }
    out = v;
    return true;
  };
  expr = [&](long &out) -> bool {
    long v;
    if (!term(v)) return false;
    while (p < toks.size() && toks[p].kind == 2 && (toks[p].text == "+" || toks[p].text == "-")) {
      std::string op = toks[p].text;
      p += 1;
      long r;
      if (!term(r)) return false;
      v = op == "+" ? v + r : v - r;
    }
    out = v;
    return true;
  };
  std::function<bool(long &)> cmpexpr, ternary;
  cmpexpr = [&](long &out) -> bool {
    long v;
    if (!expr(v)) return false;
    while (p < toks.size() && toks[p].kind == 2 &&
           (toks[p].text == "<" || toks[p].text == "<=" || toks[p].text == ">" || toks[p].text == ">=" ||
            toks[p].text == "==" || toks[p].text == "!=")) {
      std::string op = toks[p].text;
      p += 1;
      long r;
      if (!expr(r)) return false;
      if (op == "<") v = v < r;
      else if (op == "<=") v = v <= r;
      else if (op == ">") v = v > r;
      else if (op == ">=") v = v >= r;
      else if (op == "==") v = v == r;
      else v = v != r;
    }
    out = v;
    return true;
  };
  ternary = [&](long &out) -> bool {
    long c;
    if (!cmpexpr(c)) return false;
    if (!(p < toks.size() && toks[p].kind == 2 && toks[p].text == "?")) {
      out = c;
      return true;
    }
    p += 1;
    long a, b;
    if (!ternary(a)) return false;
    if (!(p < toks.size() && toks[p].kind == 2 && toks[p].text == ":")) return false;
    p += 1;
    if (!ternary(b)) return false;
    out = c ? a : b;
    return true;
  };
  factor = [&](long &out) -> bool {
    if (p >= toks.size()) return false;
    Tok tk = toks[p];
    p += 1;
    if (tk.kind == 0) {
      std::string digits = tk.text;
      while (!digits.empty() && std::string("uUlL").find(digits.back()) != std::string::npos) digits.pop_back();
      if (digits.size() >= 2 && digits.compare(0, 2, "0x") == 0) out = std::strtol(digits.c_str() + 2, nullptr, 16);
      else out = std::strtol(digits.c_str(), nullptr, 10);
      return true;
    }
    if (tk.kind == 1) {
      std::string val;
      if (!local_constant_visible(text, pos, tk.text, val)) return false;
      return int_expr_value(text, pos, val, out, depth + 1);
    }
    if (tk.text == "(") {
      long v;
      if (!ternary(v)) return false;
      if (!(p < toks.size() && toks[p].kind == 2 && toks[p].text == ")")) return false;
      p += 1;
      out = v;
      return true;
    }
    if (tk.text == "-") {
      long v;
      if (!factor(v)) return false;
      out = -v;
      return true;
    }
    return false;
  };
  long value_out = 0;
  ok = ternary(value_out);
  if (!ok) return false;
  if (p != toks.size()) return false;
  value = value_out;
  return true;
}

// Ruby local_constant_visible (line 415): the value of the nearest local constant `name = VALUE` before pos whose block
// is still open at pos.
// True when the declaration at pos is a parameter of a template header (`template <...>`).
bool in_template_header(const std::string &s, long pos) {
  long depth = 0;
  for (long o = pos - 1; o >= 0; o -= 1) {
    int c = ch(s, o);
    if (c == ';' || c == '{' || c == '}') return false;
    if (c == '>') {
      depth += 1;
    } else if (c == '<') {
      if (depth == 0) {
        long w = o - 1;
        while (w >= 0 && white_c(ch(s, w))) w -= 1;
        long we = w;
        while (w >= 0 && ident_c(ch(s, w))) w -= 1;
        return sl(s, w + 1, we + 1) == "template";
      }
      depth -= 1;
    }
  }
  return false;
}

// The end of a template parameter's default that starts at from: its top-level `,` or the `>` closing the header.
long header_default_end(const std::string &s, long from) {
  long paren = 0, angle = 0;
  for (long i = from; i < (long)s.size(); i += 1) {
    int c = ch(s, i);
    if (c == '(' || c == '[' || c == '{') paren += 1;
    else if (c == ')' || c == ']' || c == '}') paren -= 1;
    else if (c == '<') angle += 1;
    else if (paren == 0 && angle == 0 && (c == ',' || c == '>')) return i;
    else if (c == '>') angle -= 1;
    if (paren < 0) return i;
  }
  return (long)s.size();
}

bool local_constant_visible(const std::string &text, long pos, const std::string &name, std::string &value) {
  std::string seg = sl(text, 0, pos);
  bool found = false;
  long i = 0;
  while (true) {
    long k = str_index(seg, name, i);
    if (k < 0) break;
    long e = k + (long)name.size();
    i = e;
    if ((k > 0 && ident_c(ch(seg, k - 1))) || (e < (long)seg.size() && ident_c(ch(seg, e)))) continue;
    long b = k - 1;
    while (b >= 0 && white_c(ch(seg, b))) b -= 1;
    if (!(b >= 0 && ident_c(ch(seg, b)))) continue;
    long a = e;
    while (a < (long)seg.size() && white_c(ch(seg, a))) a += 1;
    if (!(ch(seg, a) == '=' && ch(seg, a + 1) != '=')) continue;
    long semi = str_index(seg, ";", a);
    if (semi < 0) continue;
    // Ruby: blk = enclosing_block(text, k); next unless blk.nil? || blk[1] > pos
    long blk_close = -1, blk_open_unused = -1;
    bool has_blk = enclosing_block(text, k, blk_open_unused, blk_close);
    if (has_blk && !(blk_close > pos)) continue;
    found = true;
    // A template parameter default (`template <bool a = false, bool b = false>`) ends at its `,` or `>`, not at the
    // `;` of the function after the header.
    if (in_template_header(text, k)) semi = header_default_end(seg, a + 1);
    value = strip(sl(seg, a + 1, semi));
  }
  return found;
}

// `false && X` is false and `true && X` is X, at the front of a carried constant expression.
static std::string fold_leading_and(const std::string &s) {
  std::string t = strip(s);
  if (t.compare(0, 9, "false && ") == 0) return "false";
  if (t.compare(0, 8, "true && ") == 0) return fold_leading_and(t.substr(8));
  return s;
}

// Ruby resolve_local_constants (line 517): the template arguments of a launch with its local constants' values.
std::string resolve_local_constants(const std::string &text, const std::string &raw_targs, long pos) {
  // Comments are not part of the arguments: `rms_norm_f32_dispatch</*do_multiply*/false, do_scale>` names no local.
  std::string targs;
  for (long c = 0; c < (long)raw_targs.size();) {
    if (raw_targs.compare((size_t)c, 2, "/*") == 0) {
      long close = str_index(raw_targs, "*/", c + 2);
      c = close < 0 ? (long)raw_targs.size() : close + 2;
      targs.push_back(' ');
      continue;
    }
    if (raw_targs.compare((size_t)c, 2, "//") == 0) {
      while (c < (long)raw_targs.size() && raw_targs[(size_t)c] != '\n') c += 1;
      continue;
    }
    targs.push_back(raw_targs[(size_t)c]);
    c += 1;
  }
  targs = strip(targs);
  bool has_ident = false;
  for (char c : targs)
    if (ident_c((unsigned char)c) && !(c >= '0' && c <= '9')) has_ident = true;
  if (!has_ident) return targs;
  long unused_close = -1;
  long unused_open = -1;
  if (!enclosing_block(text, pos, unused_open, unused_close)) return targs;
  OuterTemplate outer;
  bool has_outer = enclosing_template(text, pos, outer);
  std::string out;
  long i = 0;
  long n = (long)targs.size();
  while (i < n) {
    int c = ch(targs, i);
    if (ident_c(c) && !(c >= '0' && c <= '9')) {
      long j = i;
      while (j < n && ident_c(ch(targs, j))) j += 1;
      std::string v = sl(targs, i, j);
      // A parameter of the enclosing template is that template's, not a local: its launch is dependent.
      bool is_param = has_outer && std::find(outer.names.begin(), outer.names.end(), v) != outer.names.end();
      std::string val;
      // A template-id (`type_for_index<const T *, I>`) keeps its name: the name of an alias template is not its target.
      long after = j;
      while (after < n && white_c(ch(targs, after))) after += 1;
      bool template_id = after < n && ch(targs, after) == '<';
      bool have = !is_param && !template_id && local_constant_visible(text, pos, v, val);
      if (have) {
        // An integer expression of constants is its value. A single name (a macro, or a type alias) is carried as the
        // name. Anything else (a generic lambda's decltype(I)::value) is not carried.
        long nv;
        if (int_expr_value(text, pos, val, nv, 0)) {
          out += std::to_string(nv);
          i = j;
          continue;
        }
        bool single = !val.empty();
        for (char cc : val)
          if (!ident_c((unsigned char)cc)) single = false;
        if (!single) {
          // A constant expression (`false && c_promoted`, a constexpr call's comparison) is carried as its text, with its
          // own local names resolved the same way: the front end evaluates it in the wrapper, which sees the file's
          // constexpr functions. Its outer template parameters are substituted with the instance, as the launch's are.
          static int nesting = 0;
          if (nesting > 8) refuse("template argument " + v + " of the launch at line " + std::to_string(line_of(text, pos)) + " nests too deep");
          nesting += 1;
          // A leading literal operand decides the `&&`: `false && X` is false, `true && X` is X (a lambda's
          // `decltype(tag)::value && c_promoted`, inlined with a tag that is false or true).
          std::string sv = strip(val);
          std::string inner;
          if (sv.compare(0, 9, "false && ") == 0) inner = "false";
          else if (sv.compare(0, 8, "true && ") == 0) inner = resolve_local_constants(text, sv.substr(8), pos);
          else inner = resolve_local_constants(text, val, pos);
          // A tag substituted into the resolved text (`decltype(tag)::value && c`, with tag false) leaves the same
          // `false &&` prefix, so the folded text and the plain `false` compare equal in the dispatch dedupe.
          inner = fold_leading_and(inner);
          nesting -= 1;
          out += inner == "false" ? inner : "(" + inner + ")";
        } else {
          out += val;
        }
      } else {
        out += v;
      }
      i = j;
    } else {
      out.push_back(targs[(size_t)i]);
      i += 1;
    }
  }
  return out;
}

// Ruby template_launches (line 556): [name, targs, position] of each `<<<` after a template argument list.
struct TemplateLaunch {
  std::string name, targs;
  long pos;
};
std::vector<TemplateLaunch> template_launches(const std::string &text) {
  std::vector<TemplateLaunch> found;
  long i = 0;
  long n = (long)text.size();
  std::map<long, long> dirs = directive_ends(text);
  while (i < n) {
    auto dit = dirs.find(i);
    if (dit != dirs.end()) {
      i = dit->second;
      continue;
    }
    long e = skip_literal(text, i);
    if (e >= 0) {
      i = e;
      continue;
    }
    if (sl_n(text, i, 3) == "<<<" && text_before(text, i) == ">") {
      // the `>` closing the template arguments: the nearest one before `<<<` (a line break may come between)
      long gt = i - 1;
      while (gt >= 0 && white_c(ch(text, gt))) gt -= 1;
      long j = gt;
      long depth = 0;
      while (j >= 0) {
        if (ch(text, j) == '>') depth += 1;
        if (ch(text, j) == '<') depth -= 1;
        if (depth == 0) break;
        j -= 1;
      }
      long k = j - 1;
      while (k >= 0 && white_c(ch(text, k))) k -= 1;
      long e2 = k + 1;
      while (k >= 0 && ident_c(ch(text, k))) k -= 1;
      std::string name = sl(text, k + 1, e2);
      if (!name.empty()) {
        std::string targs = strip(sl(text, j + 1, gt));
        found.push_back(TemplateLaunch{name, resolve_local_constants(text, targs, i), i});
      }
    }
    i += 1;
  }
  return found;
}

// Ruby QUAL_WORDS (line 1191).
const std::vector<std::string> QUAL_WORDS = {"const", "volatile", "__restrict__", "__restrict", "restrict"};

// Ruby: text.index-based helpers used by the deduction code.
std::vector<std::string> remove_qual(const std::vector<std::string> &v) {
  std::vector<std::string> out;
  for (const auto &x : v)
    if (std::find(QUAL_WORDS.begin(), QUAL_WORDS.end(), x) == QUAL_WORDS.end()) out.push_back(x);
  return out;
}

// Ruby launch_macros (line 1194): name => { params, body } for the function-like macros whose body holds a launch.
struct LaunchMacro {
  std::string name;
  std::vector<std::string> params;
  std::string body;
};
// A macro body that instantiates a template (`return name<...>;`, `name<...>(...)`): the instances it names are the
// template's instances, visible only once the macro is expanded (FATTN_VEC_CASE in fattn.cu returns one per head size).
bool names_template_instance(const std::string &body) {
  long n = (long)body.size();
  for (long i = 0; i < n; i++) {
    if (!ident_c(ch(body, i)) || (i > 0 && ident_c(ch(body, i - 1)))) continue;
    long j = i;
    while (j < n && ident_c(ch(body, j))) j += 1;
    long k = j;
    while (k < n && white_c(ch(body, k))) k += 1;
    if (k >= n || ch(body, k) != '<') continue;
    long close = matching_angle(body, k);
    if (close < 0) continue;
    long m = close + 1;
    while (m < n && white_c(ch(body, m))) m += 1;
    if (m < n && ch(body, m) == '(') return true;
    long w = i - 1;
    while (w >= 0 && white_c(ch(body, w))) w -= 1;
    if (m < n && ch(body, m) == ';' && w >= 5 && sl(body, w - 5, w + 1) == "return" && (w < 6 || !ident_c(ch(body, w - 6))))
      return true;
  }
  return false;
}

std::vector<LaunchMacro> launch_macros(const std::string &text) {
  std::vector<LaunchMacro> out;
  for (const auto &sp : directive_spans(text)) {
    // Ruby: text[st...en].sub("#", "").gsub("\\\n", " ").strip
    std::string raw = sl(text, sp.first, sp.second);
    size_t hp = raw.find('#');
    if (hp != std::string::npos) raw.erase(hp, 1);
    std::string t;
    for (size_t x = 0; x < raw.size(); x++) {
      if (raw[x] == '\\' && x + 1 < raw.size() && raw[x + 1] == '\n') {
        t += ' ';
        x += 1;
      } else {
        t += raw[x];
      }
    }
    t = strip(t);
    if (t.compare(0, 6, "define") != 0 || t.size() < 6) continue;
    std::string rest = t.substr(6);
    size_t a = 0;
    while (a < rest.size() && (rest[a] == ' ' || rest[a] == '\t' || rest[a] == '\n' || rest[a] == '\r' || rest[a] == '\v' || rest[a] == '\f')) a += 1;
    rest = rest.substr(a);
    long k = 0;
    while (k < (long)rest.size() && ident_c(ch(rest, k))) k += 1;
    std::string name = sl(rest, 0, k);
    std::string after = sl(rest, k, (long)rest.size());
    if (name.empty() || after.empty() || after[0] != '(') continue;
    long close = str_index(after, ")", 0);
    if (close < 0) continue;
    std::string body = strip(sl(after, close + 1, (long)after.size()));
    bool keep = body.find("<<<") != std::string::npos || body.compare(0, 9, "template ") == 0 ||
                body.compare(0, 16, "extern template ") == 0 || names_template_instance(body);
    // A macro that expands a kept macro (FATTN_VEC_CASES_ALL_D) is kept as well, and so is one that declares explicit
    // instances (fattn-mma-f16.cuh's DECL_FATTN_MMA_F16_CASE_ALL_NCOLS2: extern DECL_...): template_instances reads its
    // declarations as instances other units define, not as calls.
    for (const auto &x : out)
      if (!keep && body.find(x.name + "(") != std::string::npos) keep = true;
    if (!keep) continue;
    LaunchMacro m;
    m.name = name;
    m.params = split_top(sl(after, 1, close));
    m.body = body;
    bool replaced = false;
    for (auto &x : out)
      if (x.name == name) {
        x = m;
        replaced = true;
      }
    if (!replaced) out.push_back(m);  // Ruby Hash: a later definition of a name replaces the value
  }
  return out;
}

// Ruby define_name_at? (line 1217).
bool define_name_at(const std::string &text, long i) {
  long ls = i;
  while (ls > 0 && ch(text, ls - 1) != '\n') ls -= 1;
  std::string pre = strip(sl(text, ls, i));
  if (pre.empty() || pre[0] != '#') return false;
  std::string rest = strip(pre.substr(1));
  if (rest.compare(0, 6, "define") != 0) return false;
  return strip(rest.size() >= 6 ? rest.substr(6) : std::string()).empty();
}

// Token pasting (`a ## b` in a macro body) joins the two tokens: the operator and the blanks around it go.
std::string paste_tokens(const std::string &s) {
  std::string out;
  for (size_t i = 0; i < s.size(); i++) {
    if (s.compare(i, 2, "##") == 0) {
      while (!out.empty() && (out.back() == ' ' || out.back() == '\t')) out.pop_back();
      i += 1;
      while (i + 1 < s.size() && (s[i + 1] == ' ' || s[i + 1] == '\t')) i += 1;
      continue;
    }
    out += s[i];
  }
  return out;
}

// A file-scope line that is only the name of an object-like macro whose text has declarations (`REGISTER_UNIT`, no
// semicolon) is replaced by that text on one line, so the declarations are pieces of their own.
std::string expand_declaration_macros(const std::string &text) {
  std::map<std::string, std::string> bodies;
  std::string out;
  long last = 0;
  for (const auto &pc : top_pieces(text)) {
    if (pc.kind == "pp") {
      std::string t = sl(text, pc.st, pc.en);
      for (size_t q; (q = t.find("\\\n")) != std::string::npos;) t.replace(q, 2, " ");
      t = strip(t);
      if (t.empty() || t[0] != '#') continue;
      t = strip(t.substr(1));
      if (t.compare(0, 6, "define") != 0 && t.compare(0, 5, "undef") != 0) continue;
      const bool def = t[0] == 'd';
      t = strip(t.substr(def ? 6 : 5));
      long k = 0;
      while (k < (long)t.size() && ident_c(ch(t, k))) k += 1;
      bodies.erase(sl(t, 0, k));
      const std::string body = strip(sl(t, k, (long)t.size()));
      if (def && ch(t, k) != '(' && body.find(';') != std::string::npos) bodies[sl(t, 0, k)] = body;
      continue;
    }
    // the macro's line, at the start of the piece that follows (it has no semicolon of its own)
    long i = pc.st;
    while (i < pc.en) {
      while (i < pc.en && white_c(ch(text, i))) i += 1;
      long j = i;
      while (j < pc.en && ident_c(ch(text, j))) j += 1;
      auto it = bodies.find(sl(text, i, j));
      if (it == bodies.end()) break;
      long k = j;
      while (k < pc.en && (ch(text, k) == ' ' || ch(text, k) == '\t' || ch(text, k) == '\r')) k += 1;
      if (k < (long)text.size() && ch(text, k) != '\n') break;
      out += sl(text, last, i) + it->second;
      last = i = j;
    }
  }
  return out + sl(text, last, (long)text.size());
}

// Ruby expand_launch_macros (line 1227): expands the calls of the launch macros in code, nested calls included.
std::string expand_launch_macros(const std::string &text, int depth) {
  auto macros = launch_macros(text);
  if (macros.empty()) return text;
  if (depth > 4) refuse("launch macros nest more than 4 deep");
  std::vector<Range> code;
  for (const auto &pc : top_pieces(text))
    if (pc.kind == "code") code.push_back(Range{pc.st, pc.en});
  size_t code_cursor = 0;
  long n = (long)text.size();
  std::string out;
  bool changed = false;
  long i = 0;
  while (i < n) {
    long e = skip_literal(text, i);
    if (e >= 0) {
      out += sl(text, i, e);
      i = e;
      continue;
    }
    if (ident_c(ch(text, i)) && !(i > 0 && ident_c(ch(text, i - 1))) && piece_at(code, code_cursor, i)) {
      long j = i;
      while (j < n && ident_c(ch(text, j))) j += 1;
      std::string name = sl(text, i, j);
      const LaunchMacro *m = nullptr;
      for (const auto &x : macros)
        if (x.name == name) m = &x;
      long k = j;
      while (k < n && white_c(ch(text, k))) k += 1;
      // The name in a macro's own #define header is not a call (see DECL_FATTN_TILE_CASE in the Ruby script).
      if (m && k < n && ch(text, k) == '(' && !define_name_at(text, i)) {
        long close = matching_paren(text, k);
        if (close < 0) refuse("unterminated call of launch macro " + name);
        std::vector<std::string> args = split_top(sl(text, k + 1, close));
        if (args.size() != m->params.size())
          refuse("launch macro " + name + " takes " + std::to_string(m->params.size()) + " arguments, its call gives " +
                 std::to_string(args.size()));
        std::string body = paste_tokens(substitute(m->body, m->params, args, false, 0));
        for (char &c : body)
          if (c == '\n') c = ' ';
        out += body;
        long nls = 0;
        for (long q = i; q <= close; q++)
          if (ch(text, q) == '\n') nls += 1;
        out += std::string((size_t)nls, '\n');
        i = close + 1;
        changed = true;
        continue;
      }
      out += name;
      i = j;
      continue;
    }
    out.push_back(text[(size_t)i]);
    i += 1;
  }
  return changed ? expand_launch_macros(out, depth + 1) : out;
}

// Ruby launch_arguments (line 1275): the argument expressions of the launch whose <<< is at i; false when not readable.
bool launch_arguments(const std::string &text, long i, std::vector<std::string> &out) {
  long k = i + 3;
  long depth = 0;
  long n = (long)text.size();
  while (k < n) {
    long e = skip_literal(text, k);
    if (e >= 0) {
      k = e;
      continue;
    }
    int c = ch(text, k);
    if (c == '(' || c == '[' || c == '{') {
      depth += 1;
    } else if (c == ')' || c == ']' || c == '}') {
      depth -= 1;
    } else if (depth == 0 && sl_n(text, k, 3) == ">>>") {
      break;
    }
    k += 1;
  }
  if (k >= n) return false;
  long p = k + 3;
  while (p < n && white_c(ch(text, p))) p += 1;
  if (ch(text, p) != '(') return false;
  long close = matching_paren(text, p);
  if (close < 0) return false;
  out = split_top(sl(text, p + 1, close));
  return true;
}

// Ruby targs_span (line 1304): [start, end) of the template arguments of the launch whose <<< is at i.
std::pair<long, long> targs_span(const std::string &text, long i) {
  long gt = i - 1;
  while (gt >= 0 && white_c(ch(text, gt))) gt -= 1;
  long j = gt;
  long depth = 0;
  while (j >= 0) {
    if (ch(text, j) == '>') depth += 1;
    if (ch(text, j) == '<') depth -= 1;
    if (depth == 0) break;
    j -= 1;
  }
  return {j + 1, gt};
}

// Ruby type_tokens (line 1319): the identifiers, `*` and `&` of a parameter's text, in order.
std::vector<std::string> type_tokens(const std::string &s) {
  std::vector<std::string> out;
  long i = 0;
  long n = (long)s.size();
  while (i < n) {
    long e = skip_literal(s, i);
    if (e >= 0) {
      i = e;
      continue;
    }
    int c = ch(s, i);
    if (c == '*' || c == '&') {
      out.push_back(std::string(1, (char)c));
      i += 1;
    } else if (ident_c(c) && !(c >= '0' && c <= '9')) {
      long j = i;
      while (j < n && ident_c(ch(s, j))) j += 1;
      out.push_back(sl(s, i, j));
      i = j;
    } else {
      i += 1;
    }
  }
  return out;
}

// The type tokens of a parameter declaration, without its declarator name. The name is the last identifier when it sits
// outside template brackets (`const T *x` drops x); an unnamed parameter keeps its last identifier, which may be a
// pack inside brackets (`std::index_sequence<I...>` keeps I, so I can be deduced from it).
std::vector<std::string> param_type_tokens(const std::string &part) {
  std::vector<std::string> out;
  std::vector<int> depth;
  long i = 0;
  long n = (long)part.size();
  int angle = 0;
  while (i < n) {
    long e = skip_literal(part, i);
    if (e >= 0) {
      i = e;
      continue;
    }
    int c = ch(part, i);
    if (c == '<') {
      angle += 1;
      i += 1;
    } else if (c == '>') {
      angle -= 1;
      i += 1;
    } else if (c == '*' || c == '&') {
      out.push_back(std::string(1, (char)c));
      depth.push_back(angle);
      i += 1;
    } else if (ident_c(c) && !(c >= '0' && c <= '9')) {
      long j = i;
      while (j < n && ident_c(ch(part, j))) j += 1;
      out.push_back(sl(part, i, j));
      depth.push_back(angle);
      i = j;
    } else {
      i += 1;
    }
  }
  if (out.size() > 1 && out.back()[0] != '*' && out.back()[0] != '&' && depth.back() == 0) out.pop_back();
  return out;
}

// Ruby type_before (line 1346): the declared type written before the identifier at i; empty when it is not a declaration.
std::vector<std::string> type_before(const std::string &text, long i) {
  std::vector<std::string> toks;
  long j = i - 1;
  while (true) {
    while (j >= 0 && white_c(ch(text, j))) j -= 1;
    if (j < 0) break;
    int c = ch(text, j);
    if (c == '*' || c == '&') {
      toks.insert(toks.begin(), std::string(1, (char)c));
      j -= 1;
    } else if (ident_c(c)) {
      long k = j;
      while (k >= 0 && ident_c(ch(text, k))) k -= 1;
      toks.insert(toks.begin(), sl(text, k + 1, j + 1));
      j = k;
    } else {
      break;
    }
  }
  static const std::vector<std::string> stop = {"return", "else", "case", "new", "delete", "throw", "do"};
  if (toks.empty() || std::find(stop.begin(), stop.end(), toks.front()) != stop.end()) return {};
  bool has_ident = false;
  for (const auto &t : toks)
    if (!t.empty() && ident_c((unsigned char)t[0]) && !(t[0] >= '0' && t[0] <= '9')) has_ident = true;
  if (!has_ident) return {};
  return toks;
}

// Ruby comma_declaration_type (line 1373): the type of a later declarator of a comma-separated declaration.
std::vector<std::string> comma_declaration_type(const std::string &text, long i) {
  // Ruby: [rindex(";", i - 1), rindex("{", i - 1), rindex("}", i - 1), rindex("(", i - 1)].compact.max
  auto rindex_at = [&](char c) -> long {
    long from = i - 1;
    if (from >= (long)text.size()) from = (long)text.size() - 1;
    for (long q = from; q >= 0; q--)
      if (text[(size_t)q] == c) return q;
    return -1;
  };
  long start = -1;
  for (char c : std::string(";{}(")) {
    long r = rindex_at(c);
    if (r >= 0 && r > start) start = r;
  }
  std::string seg = sl(text, start + 1, i);
  std::vector<std::string> parts = split_top(seg);
  if (parts.size() < 2) return {};
  std::vector<std::string> toks = type_tokens(parts[0]);
  // A declaration has a type word and a name: a single word is a call's first argument (pool2d's `ih`), not a type.
  if (toks.size() < 2) return {};
  if (!toks.back().empty() && toks.back()[0] != '*' && toks.back()[0] != '&')
    toks.pop_back();
  for (const auto &t : toks)
    if (!t.empty() && ident_c((unsigned char)t[0])) return toks;
  return {};
}

// `__device__ const float a = -0.75f;` or `static const __device__ int8_t t[4] = {0, 1, 2, 3};`: a device constant of
// scalar type, or an array of them, with an initializer. The emitter lowers it as a const global, as it does llama.cpp's
// tables (GGML_TABLE_BEGIN gives the same declaration through a macro); non-const and non-scalar types are refused.
static bool scalar_device_const(const std::string &text) {
  size_t eq = text.find('=');
  if (eq == std::string::npos) return false;
  std::string head = text.substr(0, eq);
  if (head.find('*') != std::string::npos) return false;  // a pointer (to const): a variable
  std::vector<std::string> words;
  std::string w;
  for (char c : head) {
    if (ident_c((unsigned char)c)) {
      w += c;
    } else if (!w.empty()) {
      words.push_back(w);
      w.clear();
    }
  }
  if (!w.empty()) words.push_back(w);
  static const std::set<std::string> scalars = {"float", "double", "int", "unsigned", "long", "short", "char", "bool",
                                                "half", "size_t"};
  bool is_const = false, scalar = false;
  for (const auto &x : words) {
    if (x == "const") is_const = true;
    if (scalars.count(x) || (x.size() > 2 && x.compare(x.size() - 2, 2, "_t") == 0)) scalar = true;
  }
  return is_const && scalar;
}
// A device constant of another type with an initializer (`__device__ const Op ops[2] = {{f, 1}, {g, 2}};`, a table of pointers
// to functions): kept as the scalar ones are. An emitter that has no such table refuses it by its name.
static bool device_const(const std::string &text) {
  if (scalar_device_const(text)) return true;
  const std::string t = blank_comments(text);
  const size_t eq = t.find('=');
  if (eq == std::string::npos) return false;
  const std::string head = t.substr(0, eq);
  // const applies to the object: no pointer declarator, or `*const`
  const size_t star = head.rfind('*');
  const std::vector<std::string> toks = tokens_of(head);
  if (std::find(toks.begin(), toks.end(), "const") == toks.end()) return false;
  if (star == std::string::npos) return true;
  size_t k = star + 1;
  while (k < head.size() && isspace((unsigned char)head[k])) k++;
  return head.compare(k, 5, "const") == 0;
}

// The declaration of a mutable `__device__` or `__constant__` variable (`static __device__ float t[4] = {...};`,
// `extern __constant__ P p;`), which the host reaches by its symbol (cudaMemcpyToSymbol): its names and its storage words.
// A constant (`__device__ const float a = 1.f;`) is not one: device code reads its value (scalar_device_const).
struct DeviceVar {
  std::vector<std::string> names;
  bool is_extern = false, is_static = false, is_inline = false;
};
bool device_var_decl(const std::string &text, DeviceVar &out) {
  out = DeviceVar();
  const std::string t = blank_comments(text);
  const long n = (long)t.size();
  std::vector<std::string> words;
  bool qualified = false, constant = false, managed = false;
  auto skip_group = [&](long i) {  // past the bracket group that opens at i
    long depth = 0;
    while (i < n) {
      const long lit = skip_literal(t, i);
      if (lit >= 0) { i = lit; continue; }
      const char c = t[(size_t)i];
      if (c == '(' || c == '[' || c == '{') depth += 1;
      if (c == ')' || c == ']' || c == '}') depth -= 1;
      i += 1;
      if (depth == 0) break;
    }
    return i;
  };
  for (long i = 0; i < n;) {
    const char c = t[(size_t)i];
    if (ident_c((unsigned char)c)) {
      long j = i;
      while (j < n && ident_c((unsigned char)t[(size_t)j])) j += 1;
      const std::string w = sl(t, i, j);
      i = j;
      if (w == "template" || w == "typedef" || w == "using" || w == "operator" || w == "friend" || w == "namespace" ||
          w == "__shared__" || w == "__global__" || w == "constexpr" || w == "return")
        return false;
      if (w == "__device__" || w == "__constant__") qualified = true;
      else if (w == "__managed__") managed = true;
      else if (w == "extern") out.is_extern = true;
      else if (w == "static") out.is_static = true;
      else if (w == "inline") out.is_inline = true;
      else if (w == "const") constant = true;
      else words.push_back(w);
      continue;
    }
    if (c == '(') {
      if (words.empty() || !(words.back() == "__align__" || words.back() == "alignas" || words.back() == "__attribute__")) return false;
      words.pop_back();
      i = skip_group(i);
      continue;
    }
    if (c == '<') {
      const long gt = matching_angle(t, i);
      if (gt < 0) return false;
      i = gt + 1;
      continue;
    }
    if (c == '*') constant = false;
    if (c == '#' || c == '}' || c == ')') return false;
    if (c == '=' || c == '[' || c == ';' || c == ',' || c == '{') {
      bool tag = false;
      for (const auto &w : words) tag = tag || w == "struct" || w == "class" || w == "union" || w == "enum";
      if (words.size() < (out.names.empty() ? (tag ? 3u : 2u) : 1u) || (tag && c == '{')) return false;
      out.names.push_back(words.back());
      words.clear();
      while (i < n && t[(size_t)i] != ',' && t[(size_t)i] != ';') {
        const char d = t[(size_t)i];
        const long lit = skip_literal(t, i);
        if (lit >= 0) i = lit;
        else if (d == '(' || d == '[' || d == '{') i = skip_group(i);
        else i += 1;
      }
      if (i >= n || t[(size_t)i] == ';') break;
    }
    i += 1;
  }
  if (out.names.empty() || !(qualified || managed)) return false;
  if (managed) refuse("__managed__ variable " + out.names[0] + ": managed variables are not supported");
  return !constant;
}

// The mutable device variables that the device unit defines (--kernels=FILE writes them to FILE.vars): the host expression,
// the namespaces around it (separated by "::", an unnamed one is "-") and the name.
std::vector<std::string> g_device_vars;

std::vector<std::string> ruby_split_nl(const std::string &text);

// The namespaces that the opener of a piece's linkage and namespace blocks opens
std::vector<std::string> opened_namespaces(const std::string &opener) {
  std::vector<std::string> out;
  const std::string t = blank_comments(opener);
  for (long i = 0; i < (long)t.size(); i++) {
    if (!word_at(t, i, "namespace")) continue;
    const long b = str_index(t, "{", i);
    std::string names = strip(sl(t, i + 9, b < 0 ? (long)t.size() : b));
    if (names.empty()) out.push_back("-");
    while (!names.empty()) {
      const long c = str_index(names, "::", 0);
      out.push_back(strip(c < 0 ? names : sl(names, 0, c)));
      names = c < 0 ? std::string() : sl(names, c + 2, (long)names.size());
    }
  }
  return out;
}

// A __device__ declaration that is a variable: no body and no parenthesis (a function has one of the two).
template <class P>
static bool device_variable_piece(const P &pc) {
  if (pc.body) return false;
  if (std::find(pc.toks.begin(), pc.toks.end(), "__device__") == pc.toks.end() &&
      std::find(pc.toks.begin(), pc.toks.end(), "__constant__") == pc.toks.end())
    return false;
  return str_index(pc.text, "(", 0) < 0;
}

// A leading all-caps word before a type is a macro that expands to declarations (GGML_TENSOR_BINARY_OP_LOCALS before
// `const float * src0_d`): drop it, so the declared type is the type that follows.
// Only a word the text defines with #define counts, so a template parameter named like a macro (D, T) is kept.
bool defined_macro(const std::string &text, const std::string &name) {
  const std::string key = "#define " + name;
  for (size_t p = text.find(key); p != std::string::npos; p = text.find(key, p + 1)) {
    size_t e = p + key.size();
    if (e >= text.size() || !ident_c((unsigned char)text[e])) return true;
  }
  return false;
}
std::vector<std::string> strip_macro_prefix(const std::string &text, std::vector<std::string> toks) {
  while (toks.size() > 1 && defined_macro(text, toks[0])) toks.erase(toks.begin());
  return toks;
}

// The position of the first top-level binary + or - in an expression (outside brackets and literals), or -1.
long additive_op(const std::string &a) {
  int depth = 0;
  for (long i = 0; i < (long)a.size(); i++) {
    long e = skip_literal(a, i);
    if (e >= 0) {
      i = e - 1;
      continue;
    }
    char c = a[(size_t)i];
    if (c == '(' || c == '[' || c == '{') depth += 1;
    else if (c == ')' || c == ']' || c == '}') depth -= 1;
    else if (depth == 0 && i > 0 && (c == '+' || c == '-')) return i;
  }
  return -1;
}

// Ruby argument_type (line 1384): the type of a launch argument: a literal's, or the declared type of an identifier.
std::string blank_comments(const std::string &text);
std::vector<std::string> argument_type(const std::string &text_raw, long pos, const std::string &arg, const std::string &nm) {
  // The declaration is searched in code: a comment after a declaration (`const ggml_tensor * src1 = ...; // src1 ...`) is
  // not part of the type of the next one. Comments are blanked, so the positions do not change.
  const std::string text = blank_comments(text_raw);
  bool all_num = !arg.empty();
  for (char c : arg)
    if (!((c >= '0' && c <= '9') || c == 'u' || c == 'U' || c == 'l' || c == 'L')) all_num = false;
  if (all_num) return {"int"};
  if (arg.size() > 1 && arg[0] >= '0' && arg[0] <= '9' && (arg.back() == 'f' || arg.back() == 'F')) return {"float"};
  if (!arg.empty() && arg[0] >= '0' && arg[0] <= '9' &&
      (arg.find('.') != std::string::npos || arg.find('e') != std::string::npos || arg.find('E') != std::string::npos))
    return {"double"};
  // A cast `(T) x` has the type T: diag's and fill's `(float *) dst_d`.
  std::string a = strip(arg);
  if (!a.empty() && a[0] == '(') {
    long close = matching_paren(a, 0);
    if (close >= 0 && close + 1 < (long)a.size()) {
      std::string rest = strip(sl(a, close + 1, (long)a.size()));
      if (!rest.empty() && ident_c(ch(rest, 0))) return strip_macro_prefix(text, type_tokens(sl(a, 1, close)));
    }
  }
  // ggml_cuda_cast<T>(x) returns T (its first template argument): fill's `ggml_cuda_cast<half>(value)`.
  if (a.compare(0, 15, "ggml_cuda_cast<") == 0) {
    long close = matching_angle(a, 14);
    if (close > 0) {
      std::vector<std::string> targ = split_top(sl(a, 15, close));
      if (!targ.empty()) return strip_macro_prefix(text, type_tokens(targ[0]));
    }
  }
  // A pointer expression `p + n` has the type of its pointer operand p: concat's `src0_d + i3*(...)`.
  long op = additive_op(a);
  if (op > 0) {
    std::vector<std::string> lt = argument_type(text, pos, strip(sl(a, 0, op)), nm);
    if (std::find(lt.begin(), lt.end(), "*") != lt.end()) return lt;
  }
  bool ident_only = !arg.empty();
  for (char c : arg)
    if (!ident_c((unsigned char)c)) ident_only = false;
  if (!(ident_only && !(arg[0] >= '0' && arg[0] <= '9')))
    refuse("template launch of " + nm + ": cannot deduce a template argument from the argument " + arg +
           " (only identifiers and literals)");
  // Ruby: piece = top_pieces(text).find { kind == :code && st <= pos < en }
  long lo = 0;
  for (const auto &pc : top_pieces(text))
    if (pc.kind == "code" && pc.st <= pos && pos < pc.en) {
      lo = pc.st;
      break;
    }
  bool have = false;
  std::vector<std::string> found;
  long i = lo;
  while (i < pos) {
    long e = skip_literal(text, i);
    if (e >= 0) {
      i = e;
      continue;
    }
    if (sl_n(text, i, (long)arg.size()) == arg && !(i > 0 && ident_c(ch(text, i - 1))) && i + (long)arg.size() < pos &&
        !ident_c(ch(text, i + (long)arg.size()))) {
      long after = i + (long)arg.size();
      while (after < pos && white_c(ch(text, after))) after += 1;
      int ac = ch(text, after);
      if (ac >= 0 && std::string("=;,)").find((char)ac) != std::string::npos) {
        std::vector<std::string> t = type_before(text, i);
        if (t.empty()) t = comma_declaration_type(text, i);
        if (!t.empty()) {
          found = t;
          have = true;
        }
      }
    }
    i += 1;
  }
  if (!have) refuse("template launch of " + nm + ": no declaration of " + arg + " before the launch, so its type is not known");
  return strip_macro_prefix(text, found);
}

// Ruby match_type (line 1425): the type a kernel parameter of type ptoks gives to the template parameter p.
bool match_type(const std::vector<std::string> &ptoks, const std::vector<std::string> &atoks, const std::string &p,
                std::string &out) {
  std::vector<std::string> pt = remove_qual(ptoks);
  std::vector<std::string> at = remove_qual(atoks);
  if (pt.size() == 1 && pt[0] == p) {
    out = join(at, " ");
    return true;
  }
  if (pt.size() != at.size()) return false;
  long k = -1;
  for (size_t x = 0; x < pt.size(); x++)
    if (pt[x] == p) {
      k = (long)x;
      break;
    }
  if (k < 0) return false;
  out = at[(size_t)k];
  return true;
}

std::string make_index_sequence_count(const std::string &arg);

// Ruby deduce_types (line 1436): the explicit arguments for the missing template parameters, from the launch arguments.
struct KernelTemplateRef {
  std::string params;
  std::vector<std::string> names;
  bool has_pack = false;
  long pack = 0;
};
std::vector<std::string> deduce_types(const std::string &nm, const std::string &ta, const KernelTemplateRef &kt,
                                      const std::vector<std::string> &missing, const std::vector<std::string> &args,
                                      const std::string &text, long pos) {
  std::vector<std::string> parts = split_top(kt.params);
  if (args.size() != parts.size())
    refuse("launch of " + nm + ": " + std::to_string(args.size()) + " arguments for " + std::to_string(parts.size()) +
           " kernel parameters");
  std::map<std::string, std::string> found;
  // The pack deduced from a std::index_sequence argument (kt.pack names it): its values, one per sequence element.
  std::string pack_name = kt.has_pack && kt.pack >= 0 && (size_t)kt.pack < kt.names.size() ? kt.names[(size_t)kt.pack] : "";
  std::vector<std::string> pack_values;
  for (size_t idx = 0; idx < parts.size(); idx++) {
    std::vector<std::string> ptoks = param_type_tokens(parts[idx]);
    if (!pack_name.empty() && std::find(ptoks.begin(), ptoks.end(), "index_sequence") != ptoks.end() &&
        std::find(ptoks.begin(), ptoks.end(), pack_name) != ptoks.end()) {
      std::string count = make_index_sequence_count(args[idx]);
      if (!count.empty()) {
        if (found.count(pack_name)) refuse("template launch of " + nm + "<" + ta + ">: " + pack_name + " is deduced twice");
        for (long k = 0; k < std::stol(count); k++) pack_values.push_back(std::to_string(k));
        found[pack_name] = "";  // present; its values are pack_values
        continue;
      }
    }
    for (const auto &p : missing) {
      if (std::find(ptoks.begin(), ptoks.end(), p) == ptoks.end()) continue;
      // A cast argument `(const float *)x->data` has the type of the cast, as at a call site (caller_arg_type).
      std::vector<std::string> at = caller_arg_type(text, pos, args[idx], nm);
      std::string t;
      if (!match_type(ptoks, at, p, t))
        refuse("template launch of " + nm + "<" + ta + ">: cannot deduce " + p + " from the argument " + args[idx] +
               " of type " + join(at, " "));
      if (found.count(p) && found[p] != t)
        refuse("template launch of " + nm + "<" + ta + ">: " + p + " is deduced as " + found[p] + " and as " + t +
               " (ambiguous)");
      found[p] = t;
    }
  }
  std::vector<std::string> out;
  for (const auto &p : missing) {
    if (!found.count(p)) refuse("template launch of " + nm + "<" + ta + ">: no argument gives " + p + ", so it cannot be deduced");
    if (p == pack_name) {
      for (const auto &v : pack_values) out.push_back(v);
      continue;
    }
    out.push_back(found[p]);
  }
  return out;
}

// Ruby plain_launches (line 1458): [name, end of name, position of <<<] for the launches with no template arguments.
struct PlainLaunch {
  std::string name;
  long at, pos;
};
std::vector<PlainLaunch> plain_launches(const std::string &text) {
  std::vector<PlainLaunch> out;
  long i = 0;
  long n = (long)text.size();
  while (i < n) {
    long e = skip_literal(text, i);
    if (e >= 0) {
      i = e;
      continue;
    }
    if (sl_n(text, i, 3) == "<<<") {
      long b = i - 1;
      while (b >= 0 && white_c(ch(text, b))) b -= 1;
      long e2 = b;
      while (b >= 0 && ident_c(ch(text, b))) b -= 1;
      std::string name = sl(text, b + 1, e2 + 1);
      bool digit_first = !name.empty() && name[0] >= '0' && name[0] <= '9';
      if (!(name.empty() || digit_first || ch(text, b) == '>')) out.push_back(PlainLaunch{name, e2 + 1, i});
    }
    i += 1;
  }
  return out;
}

static std::string trim(const std::string &s);

// The value of a file-level constant `constexpr int NAME = <digits>;` (or `const`), or false.
static bool file_constant_value(const std::string &text, const std::string &name, std::string &out) {
  for (long p = str_index(text, name, 0); p >= 0; p = str_index(text, name, p + 1)) {
    if ((p > 0 && ident_c(text[p - 1])) || (p + (long)name.size() < (long)text.size() && ident_c(text[p + name.size()])))
      continue;
    long ls = p;
    while (ls > 0 && text[ls - 1] != '\n') ls--;
    std::string line = sl(text, ls, p);
    if (line.find("constexpr") == std::string::npos && line.find("const ") == std::string::npos) continue;
    long q = p + (long)name.size();
    while (q < (long)text.size() && white_c(text[q])) q++;
    if (q >= (long)text.size() || text[q] != '=' || (q + 1 < (long)text.size() && text[q + 1] == '=')) continue;
    long semi = str_index(text, ";", q);
    if (semi < 0) continue;
    std::string v = trim(sl(text, q + 1, semi));
    bool digits = !v.empty();
    for (char c : v)
      if (!(c >= '0' && c <= '9')) digits = false;
    if (digits) {
      out = v;
      return true;
    }
  }
  return false;
}

// The default value of template parameter `pname` of the function template `kname`: a literal, or a file-level
// constant with a literal value (`int cols_per_warp = gdn_cols_per_warp`). False when it has no default or the
// default is not one of these.
static bool template_default_value(const std::string &text, const std::string &kname, const std::string &pname,
                                   std::string &out) {
  std::vector<std::string> tparts;
  for (const auto &tb : template_bodies(text)) {
    TmplHeader t = tb.tmpl;
    std::string header = sl(text, t.close + 1, tb.open);
    if (function_name(header) != kname) continue;
    tparts = split_top(sl(text, t.lt + 1, t.close));
    break;
  }
  for (const auto &part : tparts) {
    long eq = str_index(part, "=", 0);
    if (eq < 0) continue;
    std::string left = trim(sl(part, 0, eq));
    long e = (long)left.size();
    long b = e;
    while (b > 0 && ident_c(left[b - 1])) b--;
    if (left.substr(b, e - b) != pname) continue;
    std::string v = trim(sl(part, eq + 1, (long)part.size()));
    bool digits = !v.empty();
    for (char c : v)
      if (!(c >= '0' && c <= '9')) digits = false;
    if (digits) {
      out = v;
      return true;
    }
    // The bool literals (`bool transposed = false`) are their own values.
    if (v == "true" || v == "false") {
      out = v;
      return true;
    }
    if (!v.empty() && ident_c((unsigned char)v[0])) return file_constant_value(text, v, out);
    return false;
  }
  return false;
}

// Ruby deduce_launch_targs (line 1481): the deduced template arguments are written into the launches.
std::string deduce_launch_targs(const std::string &text_in) {
  std::string text = text_in;
  struct Edit {
    long a, b;
    std::string nw;
  };
  std::vector<Edit> edits;
  for (const auto &pl : plain_launches(text)) {
    KernelTemplate kt;
    if (!kernel_template(pl.name, kt)) continue;
    std::vector<std::string> args;
    if (!launch_arguments(text, pl.pos, args))
      refuse("template launch of " + pl.name + ": its arguments are not readable (at line " +
             std::to_string(line_of(text, pl.pos)) + ")");
    KernelTemplateRef ref{kt.params, kt.names, kt.has_pack, kt.pack};
    std::vector<std::string> deduced = deduce_types(pl.name, "", ref, kt.names, args, text, pl.pos);
    edits.push_back(Edit{pl.at, pl.at, "<" + join(deduced, ", ") + ">"});
  }
  for (const auto &tl : template_launches(text)) {
    KernelTemplate kt;
    if (!kernel_template(tl.name, kt)) continue;
    std::vector<std::string> given = split_top(tl.targs);
    if (given.size() >= kt.names.size()) continue;
    std::vector<std::string> args;
    if (!launch_arguments(text, tl.pos, args))
      refuse("template launch of " + tl.name + "<" + tl.targs + ">: its arguments are not readable (at line " +
             std::to_string(line_of(text, tl.pos)) + ")");
    std::vector<std::string> missing(kt.names.begin() + (long)given.size(), kt.names.end());
    // A missing parameter with a default (a literal, or a file-level constant with a literal value) takes the default;
    // the others are deduced from the arguments.
    std::vector<std::string> deducible;
    std::map<std::string, std::string> defaults;
    for (const auto &p : missing) {
      std::string dv;
      if (template_default_value(text, tl.name, p, dv)) defaults[p] = dv;
      else deducible.push_back(p);
    }
    KernelTemplateRef ref{kt.params, kt.names, kt.has_pack, kt.pack};
    std::vector<std::string> deduced = deduce_types(tl.name, tl.targs, ref, deducible, args, text, tl.pos);
    std::vector<std::string> filled;
    for (const auto &p : missing) {
      if (defaults.count(p)) {
        filled.push_back(defaults[p]);
      } else {
        filled.push_back(deduced[0]);
        deduced.erase(deduced.begin());
      }
    }
    auto span = targs_span(text, tl.pos);
    std::vector<std::string> all = given;
    all.insert(all.end(), filled.begin(), filled.end());
    edits.push_back(Edit{span.first, span.second, join(all, ", ")});
  }
  // Ruby: edits.sort_by { -a }, applied in that order (each edit is applied to the text as it is then).
  std::stable_sort(edits.begin(), edits.end(), [](const Edit &x, const Edit &y) { return x.a > y.a; });
  for (const auto &ed : edits) text = sl(text, 0, ed.a) + ed.nw + sl(text, ed.b, (long)text.size());
  return text;
}

static std::string trim(const std::string &s) {
  size_t a = 0, b = s.size();
  while (a < b && white_c(s[a])) a++;
  while (b > a && white_c(s[b - 1])) b--;
  return s.substr(a, b - a);
}

// The word before position i, skipping whitespace (empty at the start of the text).
static std::string word_before(const std::string &text, long i) {
  long j = i - 1;
  while (j >= 0 && white_c(text[j])) j--;
  long e = j;
  while (j >= 0 && ident_c(text[j])) j--;
  return text.substr(j + 1, e - j);
}

// ggml_cuda_kernel_launch(K, LP, args...) (ggml-cuda common.cuh) without PDL is
//   K<<<LP.block_nums, LP.block_dims, LP.shmem, LP.stream>>>(args...); CUDA_CHECK(cudaGetLastError());
// which is what this rewrite emits (llama.cpp builds without GGML_CUDA_USE_PDL; with PDL the helper launches through
// cudaLaunchKernelEx and this form would drop that). The helper's own definition (preceded by `void`) is kept.
static std::string helper_launch_rewrite(const std::string &text) {
  static const std::string key = "ggml_cuda_kernel_launch";
  const long n = (long)text.size();
  std::string out;
  long i = 0;
  while (i < n) {
    long e = skip_literal(text, i);
    if (e >= 0) {
      out += sl(text, i, e);
      i = e;
      continue;
    }
    bool at_name = text.compare(i, key.size(), key) == 0 && (i == 0 || !ident_c(text[i - 1])) &&
                   i + (long)key.size() < n && !ident_c(text[i + key.size()]);
    if (at_name) {
      long p = i + (long)key.size();
      while (p < n && white_c(text[p])) p++;
      long close = (p < n && text[p] == '(') ? matching_paren(text, p) : -1;
      if (close > p && word_before(text, i) != "void") {
        // the first top-level comma ends K (its template arguments are not split), the second ends LP
        std::vector<long> commas;
        long depth = 0, angles = 0;
        for (long j = p + 1; j < close; j++) {
          long je = skip_literal(text, j);
          if (je >= 0) {
            j = je - 1;
            continue;
          }
          char c = text[j];
          if (c == '(' || c == '[' || c == '{') depth++;
          else if (c == ')' || c == ']' || c == '}') depth--;
          else if (c == '<' && ident_c(text[j - 1]) && depth == 0) angles++;
          else if (c == '>' && angles > 0 && depth == 0) angles--;
          else if (c == ',' && depth == 0 && angles == 0) commas.push_back(j);
        }
        if (commas.size() >= 1) {
          long c1 = commas[0];
          long c2 = commas.size() >= 2 ? commas[1] : close;
          std::string kernel = trim(sl(text, p + 1, c1));
          std::string lp = trim(sl(text, c1 + 1, c2));
          std::string args = c2 < close ? trim(sl(text, c2 + 1, close)) : std::string();
          bool name_ok = !kernel.empty() && ident_c((unsigned char)kernel[0]) && lp.size() > 0 &&
                         ident_c((unsigned char)lp[0]) && lp.find(' ') == std::string::npos;
          if (name_ok) {
            out += kernel + "<<<" + lp + ".block_nums, " + lp + ".block_dims, " + lp + ".shmem, " + lp + ".stream>>>(" +
                   args + "); CUDA_CHECK(cudaGetLastError())";
            i = close + 1;
            continue;
          }
        }
      }
    }
    out += text[i];
    i++;
  }
  return out;
}

// Ruby launch_prepare (line 1509): the launch forms before the scan.
// The parameter lists of the __global__ functions named name, declarations and definitions: each parameter's default
// argument, or "". Lists of one length are one kernel's (C++ lets a declaration and the definition share the defaults out);
// a template's parameter names are in tparams.
std::map<size_t, std::vector<std::string>> kernel_defaults(const std::string &src, const std::vector<Piece> &pieces,
                                                           const std::string &name, std::vector<std::string> &tparams,
                                                           bool &has_pack) {
  std::map<size_t, std::vector<std::string>> out;
  has_pack = false;
  for (const auto &pc : pieces) {
    if (pc.kind == "pp") continue;
    std::string t = blank_comments(sl(src, pc.st, pc.en));
    if (str_index(t, "__global__", 0) < 0 || str_index(t, name, 0) < 0) continue;
    std::string q = remove_words(t, DEVICE_QUALIFIERS);
    long k = 0;
    std::vector<std::string> toks = tokens_of(q);
    if (!toks.empty() && toks.front() == "template") {
      long lt = index_code(q, '<', 0);
      long close = matching_angle(q, lt);
      if (lt < 0 || close < 0) continue;
      tparams.clear();
      for (const auto &part : split_top(sl(q, lt + 1, close))) tparams.push_back(declared_name(part));
      k = close + 1;
    }
    if (function_name(sl(q, k, (long)q.size())) != name) continue;
    long open = index_code(q, '(', k);
    long close = open < 0 ? -1 : matching_paren(q, open);
    if (close < 0) continue;
    std::vector<std::string> parts = split_top(sl(q, open + 1, close));
    std::vector<std::string> &defs = out[parts.size()];
    defs.resize(parts.size());
    for (size_t i = 0; i < parts.size(); i++) {
      if (parts[i].find("...") != std::string::npos) has_pack = true;
      std::string head = ruby_split_eq0(parts[i]);
      if (head.size() < parts[i].size()) defs[i] = strip(parts[i].substr(head.size() + 1));
    }
  }
  return out;
}

// A kernel is launched through its address, which has no default arguments: a launch that leaves some out gets them
// written into its argument list.
std::string fill_default_arguments(const std::string &text) {
  const std::string &src = g_has_kernel_text ? g_kernel_text : text;
  std::vector<Piece> pieces;
  std::map<long, std::string> inserts;  // the position of an argument list's `)` => what goes before it
  for (long i = str_index(text, "<<<", 0); i >= 0; i = str_index(text, "<<<", i + 3)) {
    long b = i - 1;
    while (b >= 0 && white_c(ch(text, b))) b -= 1;
    std::string targs;
    if (ch(text, b) == '>') {
      auto [from, to] = targs_span(text, i);
      targs = sl(text, from, to);
      b = from - 2;
      while (b >= 0 && white_c(ch(text, b))) b -= 1;
    }
    long e = b;
    while (b >= 0 && ident_c(ch(text, b))) b -= 1;
    std::string name = sl(text, b + 1, e + 1);
    std::vector<std::string> args;
    if (name.empty() || !launch_arguments(text, i, args)) continue;
    bool expands = false;  // a pack expansion: the number of arguments is not known here
    for (const auto &arg : args) expands = expands || arg.find("...") != std::string::npos;
    if (expands) continue;
    if (pieces.empty()) kernel_search_pieces(src, 0, pieces);
    std::vector<std::string> tparams;
    bool has_pack = false;
    const auto lists = kernel_defaults(src, pieces, name, tparams, has_pack);
    if (has_pack || lists.count(args.size())) continue;
    const std::vector<std::string> *only = nullptr;
    int fits = 0;
    for (const auto &[n, defs] : lists) {
      if (n <= args.size()) continue;
      bool all = true;
      for (size_t k = args.size(); k < n; k++) all = all && !defs[k].empty();
      if (all) { only = &defs; fits++; }
    }
    if (fits != 1) continue;
    std::string added;
    for (size_t k = args.size(); k < only->size(); k++) added += (added.empty() && args.empty() ? "" : ", ") + (*only)[k];
    std::vector<std::string> explicit_args = split_top(targs);
    if (!tparams.empty() && explicit_args.size() == tparams.size())
      added = substitute(added, tparams, explicit_args, false, 0);
    // the list's `)`: the first `(` after the configuration opens it
    long p = i + 3;
    for (long depth = 0; p < (long)text.size(); p++) {
      long skip = skip_literal(text, p);
      if (skip >= 0) { p = skip - 1; continue; }
      int c = ch(text, p);
      if (c == '(' || c == '[' || c == '{') depth++;
      else if (c == ')' || c == ']' || c == '}') depth--;
      else if (depth == 0 && sl_n(text, p, 3) == ">>>") break;
    }
    p = str_index(text, "(", p);
    long close = p < 0 ? -1 : matching_paren(text, p);
    if (close >= 0) inserts[close] = added;
  }
  if (inserts.empty()) return text;
  std::string out;
  long from = 0;
  for (const auto &[at, added] : inserts) {
    out += sl(text, from, at) + added;
    from = at;
  }
  return out + sl(text, from, (long)text.size());
}

std::string launch_prepare(const std::string &text) {
  std::string t = fill_default_arguments(expand_launch_macros(helper_launch_rewrite(text), 0));
  g_expanded = t;
  return deduce_launch_targs(t);
}

// Ruby template_head_of (line 872): the parameter names and parts of a template function's definition.
bool template_head_of(const std::string &text, const std::string &name, TemplateHead &out) {
  for (const auto &tb : template_bodies(text)) {
    TmplHeader t = tb.tmpl;
    std::string header = sl(text, t.close + 1, tb.open);
    if (function_name(header) != name) continue;
    long lp = str_index(header, "(", 0);
    if (lp < 0) continue;
    long rp = matching_paren(header, lp);
    std::vector<std::string> parts = split_top(sl(header, lp + 1, rp));
    std::vector<std::string> names;
    long pack = -1;
    for (const auto &pr : split_top(sl(text, t.lt + 1, t.close))) {
      if (pack < 0 && pr.find("...") != std::string::npos) pack = (long)names.size();
      names.push_back(declared_name(strip(ruby_split_eq0(pr))));
    }
    out.names = names;
    out.parts = parts;
    out.pos = tb.open;
    out.pack = pack;
    return true;
  }
  return false;
}

// The element count N of a `std::make_index_sequence<N>{}` argument (N a literal), or "" for any other argument. A count
// that names something else (an enclosing template parameter) is refused: its instances are not known here.
std::string make_index_sequence_count(const std::string &arg) {
  std::string a = strip(arg);
  long at = str_index(a, "make_index_sequence<", 0);
  if (at < 0) return "";
  long open = at + (long)std::string("make_index_sequence").size();
  long close = matching_angle(a, open);
  if (close < 0) return "";
  std::string count = strip(sl(a, open + 1, close));
  bool digits = !count.empty();
  for (char c : count)
    if (c < '0' || c > '9') digits = false;
  if (!digits)
    refuse("std::make_index_sequence<" + count + ">: the count is not a literal, so the pack's length is not known here");
  return count;
}

// True when a `std::make_index_sequence<N>{}` argument has a count that is not a literal yet (an enclosing template
// parameter), so its pack's length is not known at this call.
bool open_index_sequence(const std::string &arg) {
  std::string a = strip(arg);
  long at = str_index(a, "make_index_sequence<", 0);
  if (at < 0) return false;
  long open = at + (long)std::string("make_index_sequence").size();
  long close = matching_angle(a, open);
  if (close < 0) return false;
  std::string count = strip(sl(a, open + 1, close));
  if (count.empty()) return true;
  for (char c : count)
    if (c < '0' || c > '9') return true;
  return false;
}

// A call in a template body with such an argument belongs to that template's instances, which are substituted into
// the body later: it is not expanded here.
bool inside_open_index_sequence(const std::string &text, long pos, const std::vector<std::string> &args) {
  bool open = false;
  for (const auto &a : args)
    if (open_index_sequence(a)) open = true;
  OuterTemplate o;
  return open && enclosing_template(text, pos, o);
}

// Ruby deduce_call_targs (line 889): the explicit template arguments of a call, deduced from the argument types.
bool deduce_call_targs(const std::string &text, const std::string &name, long pos,
                       const std::vector<std::string> &args, std::vector<std::string> &out) {
  TemplateHead head;
  if (!template_head_of(text, name, head)) return false;
  // A call with another number of arguments is an overload (set_rows_cuda's plain one), not this template's call. The
  // parameters with a default value may be left out (rms_norm_f32_cuda's scale_out).
  size_t fewest = 0;
  for (const auto &p : head.parts)
    if (str_index(p, "=", 0) < 0) fewest += 1;
  if (args.size() > head.parts.size() || args.size() < fewest) return false;
  std::map<std::string, std::string> found;
  // A parameter pack deduced from a std::index_sequence argument: its values, one per element of the sequence.
  std::vector<std::string> pack_values;
  std::string pack_name = head.pack >= 0 ? head.names[(size_t)head.pack] : std::string();
  for (size_t idx = 0; idx < head.parts.size(); idx++) {
    if (idx >= args.size()) break;
    std::vector<std::string> ptoks = param_type_tokens(head.parts[idx]);
    if (!pack_name.empty() && std::find(ptoks.begin(), ptoks.end(), "index_sequence") != ptoks.end() &&
        std::find(ptoks.begin(), ptoks.end(), pack_name) != ptoks.end()) {
      std::string count = make_index_sequence_count(args[idx]);
      if (!count.empty()) {
        if (!pack_values.empty() || found.count(pack_name))
          refuse("call of " + name + ": " + pack_name + " is deduced twice (at line " +
                 std::to_string(line_of(text, pos)) + ")");
        long n = std::stol(count);
        for (long k = 0; k < n; k++) pack_values.push_back(std::to_string(k));
        found[pack_name] = "";  // present; its values are pack_values
        continue;
      }
    }
    for (const auto &p : head.names) {
      if (std::find(ptoks.begin(), ptoks.end(), p) == ptoks.end()) continue;
      std::vector<std::string> at = caller_arg_type(text, pos, args[idx], name);
      std::string t;
      if (!match_type(ptoks, at, p, t))
        refuse("call of " + name + ": " + p + " cannot be deduced from the argument " + args[idx] + " of type " +
               join(at, " ") + " (at line " + std::to_string(line_of(text, pos)) + ")");
      if (found.count(p) && found[p] != t)
        refuse("call of " + name + ": " + p + " is deduced as " + found[p] + " and as " + t + " (ambiguous, at line " +
               std::to_string(line_of(text, pos)) + ")");
      found[p] = t;
    }
  }
  out.clear();
  for (const auto &p : head.names) {
    if (!found.count(p)) {
      // A parameter no argument gives takes its default, as C++ does (`bool transposed = false`).
      std::string dv;
      if (!template_default_value(text, name, p, dv))
        refuse("call of " + name + " (at line " + std::to_string(line_of(text, pos)) + "): no argument gives " + p +
               ", so it cannot be deduced");
      found[p] = dv;
    }
    if (p == pack_name) {
      for (const auto &v : pack_values) out.push_back(v);
      continue;
    }
    out.push_back(found[p]);
  }
  return true;
}

// deduce_call_targs for only the names in missing (the template arguments a call leaves out): name -> its type.
std::map<std::string, std::string> deduce_missing_targs(const std::string &text, const std::string &name, long pos,
                                                        const std::vector<std::string> &args,
                                                        const std::vector<std::string> &missing) {
  TemplateHead head;
  if (!template_head_of(text, name, head)) refuse("call of " + name + ": its template is not in the unit");
  std::map<std::string, std::string> found;
  std::string pack_name = head.pack >= 0 ? head.names[(size_t)head.pack] : std::string();
  for (size_t idx = 0; idx < head.parts.size() && idx < args.size(); idx++) {
    std::vector<std::string> ptoks = param_type_tokens(head.parts[idx]);
    // A pack deduced from a std::index_sequence argument: its values joined with kPackSep (the caller splits them).
    if (!pack_name.empty() && std::find(ptoks.begin(), ptoks.end(), "index_sequence") != ptoks.end() &&
        std::find(ptoks.begin(), ptoks.end(), pack_name) != ptoks.end() &&
        std::find(missing.begin(), missing.end(), pack_name) != missing.end()) {
      std::string count = make_index_sequence_count(args[idx]);
      if (!count.empty()) {
        std::string joined;
        for (long k = 0; k < std::stol(count); k++) joined += (k ? std::string(1, kPackSep) : std::string()) + std::to_string(k);
        found[pack_name] = joined;
        continue;
      }
    }
    for (const auto &p : missing) {
      if (std::find(ptoks.begin(), ptoks.end(), p) == ptoks.end()) continue;
      std::vector<std::string> at = caller_arg_type(text, pos, args[idx], name);
      std::string t;
      if (!match_type(ptoks, at, p, t))
        refuse("call of " + name + ": " + p + " cannot be deduced from the argument " + args[idx] + " of type " +
               join(at, " ") + " (at line " + std::to_string(line_of(text, pos)) + ")");
      if (found.count(p) && found[p] != t)
        refuse("call of " + name + ": " + p + " is deduced as " + found[p] + " and as " + t + " (ambiguous, at line " +
               std::to_string(line_of(text, pos)) + ")");
      found[p] = t;
    }
  }
  for (const auto &p : missing)
    if (!found.count(p)) {
      // As deduce_call_targs: a parameter no argument gives takes its default.
      std::string dv;
      if (!template_default_value(text, name, p, dv))
        refuse("call of " + name + " (at line " + std::to_string(line_of(text, pos)) + "): no argument gives " + p +
               ", so it cannot be deduced");
      found[p] = dv;
    }
  return found;
}


// The parameter texts of the function pointer type that the function enclosing pos returns, resolved through a
// typedef and a template alias: `to_fp16_cuda_t ggml_get_to_fp16_cuda(...)` with `typedef to_t_cuda_t<half>
// to_fp16_cuda_t;` and `template <typename T> using to_t_cuda_t = void (*)(const void * x, T * y, ...);`. False when
// the chain is not of that form (the caller then refuses the site).
bool fnptr_return_params(const std::string &text, long pos, std::vector<std::string> &out) {
  long ls = pos;
  while (ls > 0) {
    if (text[(size_t)(ls - 1)] == '\n' && ls < (long)text.size() && (isalpha((unsigned char)text[(size_t)ls]) || text[(size_t)ls] == '_')) break;
    ls -= 1;
  }
  long le = str_index(text, "\n", ls);
  if (le < 0) le = (long)text.size();
  std::vector<std::string> head = tokens_of(sl(text, ls, le));
  if (head.size() < 2) return false;
  size_t r = head[0] == "static" || head[0] == "inline" ? 1 : 0;
  if (r >= head.size()) return false;
  const std::string ret = head[r];
  // typedef TARGET ret;
  long td = str_index(text, " " + ret + ";", 0);
  if (td < 0) return false;
  long ts = td;
  while (ts > 0 && text[(size_t)(ts - 1)] != ';' && text[(size_t)(ts - 1)] != '\n' && text[(size_t)(ts - 1)] != '}') ts -= 1;
  std::vector<std::string> tt = tokens_of(sl(text, ts, td));
  if (tt.empty() || tt[0] != "typedef") return false;
  std::string target = strip(sl(text, ts + 7, td));  // after "typedef"
  std::string alias = target, targs;
  long lt = str_index(target, "<", 0);
  if (lt >= 0) {
    long gt = matching_angle(target, lt);
    if (gt < 0) return false;
    alias = strip(sl(target, 0, lt));
    targs = sl(target, lt + 1, gt);
  }
  std::string fn;
  if (lt < 0) return false;  // the typedef must name a template alias
  // template <...> using alias = FNPTR;
  long us = str_index(text, "using " + alias + " =", 0);
  if (us < 0) return false;
  long hdr = -1;  // the nearest `template` before the alias
  for (long q = str_index(text, "template", 0); q >= 0 && q < us; q = str_index(text, "template", q + 1)) hdr = q;
  if (hdr < 0) return false;
  long hlt = str_index(text, "<", hdr), hgt = hlt < 0 ? -1 : matching_angle(text, hlt);
  if (hgt < 0 || hgt > us) return false;
  std::vector<std::string> names;
  for (const auto &d : split_top(sl(text, hlt + 1, hgt))) {
    std::vector<std::string> dt = tokens_of(d);
    if (dt.empty()) return false;
    names.push_back(dt.back());
  }
  long eq = us + (long)("using " + alias + " =").size();
  long semi = str_index(text, ";", eq);
  if (semi < 0) return false;
  fn = strip(sl(text, eq, semi));
  std::vector<std::string> args = split_top(targs);
  if (args.size() != names.size()) return false;
  fn = substitute(fn, names, args, false, 0);
  // void (*)(params)
  long pp = str_index(fn, ")(", 0);
  if (pp < 0) return false;
  long open = pp + 1, close = matching_paren(fn, open);
  if (close < 0) return false;
  out = split_top(sl(fn, open + 1, close));
  return true;
}

// Ruby template_instances (line 911): the concrete argument lists that instantiate template function name.
// Memoized per text (identity), like the Ruby script.
IdentKey g_instances_key;
std::map<std::string, std::vector<std::vector<std::string>>> g_instances;

// An overload is identified by its name, its number of template parameters and its number of function parameters
// ("name#N/P"): two overloads of one name are different functions, so a call into the other one is not a cycle
// (set-rows has a three-parameter primary and a two-parameter overload of set_rows_cuda that calls it).
// A key without "#" is the name alone (the top-level call, whose overload is not known here).
// The key also carries the fewest arguments a call may pass ("name#N/P/M"): a parameter with a default value may be
// left out (launch_fattn's async_kv_preload), so a call with fewer arguments than P is still a call of this overload.
std::string overload_key(const std::string &name, long ntparams, long nparams, long nmin = -1) {
  if (nmin < 0) nmin = nparams;
  return name + "#" + std::to_string(ntparams) + "/" + std::to_string(nparams) + "/" + std::to_string(nmin);
}
std::string key_name(const std::string &key) { return key.substr(0, key.find('#')); }
long key_parts(const std::string &key) {  // P: the number of function parameters
  size_t last = key.rfind('/');
  if (last == std::string::npos || key.find('#') == std::string::npos) return -1;
  size_t prev = key.rfind('/', last - 1);
  return prev == std::string::npos ? -1 : std::stol(key.substr(prev + 1, last - prev - 1));
}
long key_min(const std::string &key) {  // M: the fewest arguments a call of this overload passes
  size_t last = key.rfind('/');
  return last == std::string::npos || key.find('#') == std::string::npos ? -1 : std::stol(key.substr(last + 1));
}

// What the call site at pos is: 1 in an explicit instantiation declaration (`extern template void f<T>(...);`, mmq.cuh's
// `extern DECL_MMQ_CASE(...)`), 2 in an explicit instantiation definition (`template void f<T>(...);`), 0 otherwise.
// The statement is read back to the previous `;` or brace of the code, the directives blanked (a #define's body has its
// own semicolons). The blanked text is kept for the text it was made from.
IdentKey g_stmt_code_key;
std::string g_stmt_code;
int explicit_instantiation(const std::string &text, long pos) {
  if (!g_stmt_code_key.is(text)) {
    g_stmt_code = code_without_directives(text);
    g_stmt_code_key.set(text);
  }
  const std::string &code = g_stmt_code;
  long b = pos - 1;
  while (b >= 0 && ch(code, b) != ';' && ch(code, b) != '{' && ch(code, b) != '}') b -= 1;
  std::vector<std::string> toks = tokens_of(sl(code, b + 1, pos));
  if (toks.size() >= 2 && toks[0] == "extern" && toks[1] == "template") return 1;
  if (toks.size() >= 2 && toks[0] == "template" && toks[1] != "<") return 2;
  return 0;
}

// An instance's arguments compared by value (constant_key: `(8)/ 2` and `4` are one argument), the others without their
// blanks, to tell two spellings of one instance.
std::string instance_key(const std::string &text, long pos, const std::vector<std::string> &args) {
  std::string k;
  for (const auto &a : args) {
    for (char c : constant_key(text, pos, strip(a)))
      if (!white_c((unsigned char)c)) k += c;
    k += ',';
  }
  return k;
}

std::vector<std::vector<std::string>> template_instances(const std::string &name, const std::string &text,
                                                       const std::vector<std::string> &stack,
                                                       const std::string &key_arg = std::string()) {
  const std::string key = key_arg.empty() ? name : key_arg;
  const long parts = key_parts(key);
  if (std::find(stack.begin(), stack.end(), key) != stack.end()) {
    std::vector<std::string> path;
    for (const auto &k : stack) path.push_back(key_name(k));
    path.push_back(key_name(key));
    refuse("dependent launch: " + join(path, " -> ") + " instantiates itself through its template arguments");
  }
  if (!g_instances_key.is(text)) {
    g_instances_key.set(text);
    g_instances.clear();
  }
  auto memo = g_instances.find(key);
  if (memo != g_instances.end()) return memo->second;
  std::vector<std::pair<std::vector<std::string>, long>> sites;
  // A call that names only some template arguments (get_rows_cuda_q<QK, QR, dq>(...) with dst_t left out): the rest are
  // deduced from the call's own arguments, and the explicit ones are kept.
  TemplateHead head;
  bool have_head = template_head_of(text, name, head);
  // An instance declared `extern template` is defined by another unit: this unit does not instantiate it, even where it
  // calls it (mmq.cu calls mul_mat_q_case<T> for every T; each mmq-instance-*.cu defines one). An explicit instantiation
  // definition in the unit still makes it one of the unit's (mmq-instance-q4_0.cu's DECL_MMQ_CASE after the header's
  // extern one).
  std::set<std::string> extern_insts, defined_insts;
  for (const auto &cs : call_sites(text, name)) {
    const int ex = explicit_instantiation(text, cs.second);
    if (ex == 1) {
      extern_insts.insert(instance_key(text, cs.second, split_top(cs.first)));
      continue;
    }
    if (ex == 2) defined_insts.insert(instance_key(text, cs.second, split_top(cs.first)));
    std::vector<std::string> targs = split_top(cs.first);
    // A block-local constant of the call's body (cols_per_block in `launch_fattn<DV, cols_per_block/ncols2, ncols2>`) is
    // its value at this call, so the instance argument does not name it.
    for (auto &t : targs) t = resolve_local_constants(text, t, cs.second);
    if (parts >= 0) {  // a call of another overload of the name has another number of function parameters
      const long fewest = key_min(key) < 0 ? parts : key_min(key);
      long k = cs.second + (long)name.size();
      while (k < (long)text.size() && white_c(ch(text, k))) k += 1;
      long close = matching_angle(text, k);
      long open = close < 0 ? -1 : close + 1;
      while (open >= 0 && open < (long)text.size() && white_c(ch(text, open))) open += 1;
      if (open >= 0 && open < (long)text.size() && ch(text, open) == '(') {
        long cend = matching_paren(text, open);
        // Between the required and all parameters: the defaulted ones may be left out.
        if (cend > open) {
          const long argc = (long)split_top(sl(text, open + 1, cend)).size();
          if (argc > parts || argc < fewest) continue;
        }
      }
    }
    // A parameter pack is greedy: the explicit arguments after it all go to the pack, so the names after the pack are not
    // given explicitly. They are deduced from the call's arguments (softmax's launch_soft_max_kernels<32, ..., 4096>(x,
    // mask, ...) leaves T to mask), and the explicit ones stay with the pack.
    size_t after_pack = have_head && head.pack >= 0 ? head.names.size() - (size_t)head.pack - 1 : 0;
    if (have_head && (targs.size() < head.names.size() || after_pack > 0)) {
      long k = cs.second + (long)name.size();
      while (k < (long)text.size() && white_c(ch(text, k))) k += 1;
      long close = matching_angle(text, k);
      long open = close < 0 ? -1 : close + 1;
      while (open >= 0 && open < (long)text.size() && white_c(ch(text, open))) open += 1;
      if (open >= 0 && ch(text, open) != '(') {
        // `return name<...>;` (a function pointer, not a call): the missing arguments come from the type the enclosing
        // function returns, matched against the template's parameters.
        std::vector<std::string> fp;
        if (fnptr_return_params(text, cs.second, fp) && fp.size() == head.parts.size()) {
          std::vector<std::string> missing(head.names.begin() + (long)targs.size(), head.names.end());
          for (const auto &p : missing) {
            std::string t;
            for (size_t idx = 0; idx < head.parts.size() && t.empty(); idx++) {
              std::vector<std::string> ptoks = type_tokens(head.parts[idx]);
              if (std::find(ptoks.begin(), ptoks.end(), p) != ptoks.end()) match_type(ptoks, type_tokens(fp[idx]), p, t);
            }
            if (t.empty()) refuse("call of " + name + ": " + p + " cannot be taken from the function pointer that line " +
                                  std::to_string(line_of(text, cs.second)) + " returns");
            targs.push_back(t);
          }
        }
      }
      if (open >= 0 && ch(text, open) == '(') {
        std::vector<std::string> cargs = split_top(sl(text, open + 1, matching_paren(text, open)));
        if (cargs.size() != head.parts.size()) {
          sites.push_back({targs, cs.second});  // another overload of the name
          continue;
        }
        size_t first_missing = after_pack > 0 ? head.names.size() - after_pack : targs.size();
        std::vector<std::string> missing(head.names.begin() + (long)first_missing, head.names.end());
        if (inside_open_index_sequence(text, cs.second, cargs)) continue;
        std::map<std::string, std::string> got = deduce_missing_targs(text, name, cs.second, cargs, missing);
        for (const auto &p : missing) {
          // A deduced pack comes back as its values, one per element (deduce_missing_targs).
          std::string v = got[p];
          size_t from = 0;
          for (size_t cut = v.find(kPackSep); cut != std::string::npos; cut = v.find(kPackSep, from)) {
            targs.push_back(v.substr(from, cut - from));
            from = cut + 1;
          }
          targs.push_back(v.substr(from));
        }
      }
    }
    sites.push_back({targs, cs.second});
  }
  // `return name<...>;`: a function pointer, not a call. The missing template arguments are the parameter types of the
  // function pointer the enclosing function returns (convert.cu's ggml_get_to_fp16_cuda: dst_t from to_fp16_cuda_t).
  TemplateHead rhead;
  if (template_head_of(text, name, rhead)) {
    const auto dspans = directive_spans(text);
    for (long p = str_index(text, name, 0); p >= 0; p = str_index(text, name, p + 1)) {
      bool word = (p == 0 || !ident_c((unsigned char)text[(size_t)(p - 1)])) &&
                  (p + (long)name.size() >= (long)text.size() || !ident_c((unsigned char)text[(size_t)(p + (long)name.size())]));
      if (!word) continue;
      // A #define's body is not code: its uses are seen where the macro is expanded (call_sites skips directives too).
      bool in_directive = false;
      for (const auto &sp : dspans)
        if (p >= sp.first && p < sp.second) in_directive = true;
      if (in_directive) continue;
      {  // a match in a // comment (on its line, before the match) is not code
        long ls = p;
        while (ls > 0 && text[(size_t)(ls - 1)] != '\n') ls -= 1;
        if (str_index(text, "//", ls) >= 0 && str_index(text, "//", ls) < p) continue;
      }
      long lt = p + (long)name.size();
      while (lt < (long)text.size() && white_c(ch(text, lt))) lt += 1;
      long wend = p - 1;
      while (wend >= 0 && white_c(ch(text, wend))) wend -= 1;
      long wstart = wend;
      while (wstart >= 0 && ident_c((unsigned char)text[(size_t)wstart])) wstart -= 1;
      if (sl(text, wstart + 1, wend + 1) != "return") continue;
      // `return name;` (no arguments): every template argument comes from the returned function pointer's type.
      std::vector<std::string> targs;
      long gt = -1;
      if (lt < (long)text.size() && ch(text, lt) == '<') {
        gt = matching_angle(text, lt);
        if (gt < 0) continue;
        targs = split_top(sl(text, lt + 1, gt));
      } else if (!(lt < (long)text.size() && ch(text, lt) == ';')) {
        continue;
      }
      if (targs.size() >= rhead.names.size()) {
        sites.push_back({targs, p});
        continue;
      }
      // `return name<...>(args)` is a call that leaves out a defaulted argument (`return init<16, 64>(device)`), not a
      // function pointer: the call's own arguments and the default give the rest, as in the calls above.
      long after = gt + 1;
      while (after < (long)text.size() && white_c(ch(text, after))) after += 1;
      if (after < (long)text.size() && ch(text, after) == '(') continue;
      std::vector<std::string> fp;
      if (!fnptr_return_params(text, p, fp) || fp.size() != rhead.parts.size())
        refuse("call of " + name + " (at line " + std::to_string(line_of(text, p)) + "): the function pointer returned there does not give its template arguments");
      for (size_t k = targs.size(); k < rhead.names.size(); k++) {
        std::string t;
        for (size_t idx = 0; idx < rhead.parts.size() && t.empty(); idx++) {
          std::vector<std::string> ptoks = type_tokens(rhead.parts[idx]);
          if (std::find(ptoks.begin(), ptoks.end(), rhead.names[k]) != ptoks.end()) match_type(ptoks, type_tokens(fp[idx]), rhead.names[k], t);
        }
        if (t.empty()) refuse("call of " + name + ": " + rhead.names[k] + " cannot be taken from the function pointer at line " + std::to_string(line_of(text, p)));
        targs.push_back(t);
      }
      sites.push_back({targs, p});
    }
  }
  // Calls without explicit template arguments: their arguments' types give the instance (softmax's soft_max_f32_cuda).
  for (const auto &pc : plain_call_sites(text, name)) {
    // Another overload of the name: fewer arguments than its required parameters, or more than its parameters.
    if (parts >= 0 && ((long)pc.first.size() > parts || (long)pc.first.size() < key_min(key))) continue;
    if (inside_open_index_sequence(text, pc.second, pc.first)) continue;
    std::vector<std::string> deduced;
    if (deduce_call_targs(text, name, pc.second, pc.first, deduced)) sites.push_back({deduced, pc.second});
  }
  std::vector<std::vector<std::string>> out;
  std::vector<std::string> next_stack = stack;
  next_stack.push_back(key);
  for (auto &site : sites) {
    std::vector<std::string> args = site.first;
    long pos = site.second;
    OuterTemplate outer;
    bool has_outer = enclosing_template(text, pos, outer);
    // A bare local constant of the enclosing body (fallback in mmq's mul_mat_q_case) is its literal value.
    if (has_outer) {
      for (auto &a : args) {
        std::string v = strip(a);
        bool plain = !v.empty();
        for (char c : v)
          if (!ident_c((unsigned char)c)) plain = false;
        if (plain && std::find(outer.names.begin(), outer.names.end(), v) == outer.names.end()) {
          std::string val;
          if (local_constant(text, outer.open, pos, v, val)) a = val;
        }
      }
    }
    bool mentions = false;
    if (has_outer) {
      for (const auto &a : args)
        for (const auto &tk : tokens_of(a))
          if (std::find(outer.names.begin(), outer.names.end(), tk) != outer.names.end()) mentions = true;
    }
    if (has_outer && mentions) {
      const std::string outer_key = overload_key(outer.fname, (long)outer.names.size(), outer.parts, outer.min_parts);
      // A call in an `if constexpr` branch of the enclosing template is an instance only where that branch is taken
      // (ggml-cuda's fattn-tile: switch_ncols2 calls switch_ncols1<DKQ, DV, 4> under `DKQ != 320`, so DKQ = 320 has no
      // such instance; the front end would instantiate the discarded call and fail on a kernel config it lacks).
      const std::vector<CxBranch> guards = enclosing_constexpr_branches(code_without_directives(text), outer.open, pos);
      for (const auto &inst : template_instances(outer.fname, text, next_stack, outer_key)) {
        if (!guards.empty()) {
          std::string why;
          const int taken = guards_taken(text, pos, outer, inst, guards, why);
          if (taken < 0)
            refuse("call of " + name + " at line " + std::to_string(line_of(text, pos)) +
                   " is in a branch of " + outer.fname + " whose condition cannot be evaluated: " + why);
          if (taken == 0) continue;
        }
        // A pack expands to several arguments: the list is split again after the substitution.
        std::vector<std::string> subbed;
        for (const auto &a : args) subbed.push_back(substitute(a, outer.names, inst, outer.has_pack, outer.pack));
        out.push_back(split_top(join(subbed, ", ")));
      }
    } else {
      out.push_back(args);
    }
  }
  // Ruby: out.uniq (first occurrences kept, in order).
  std::vector<std::vector<std::string>> uniq;
  for (const auto &x : out) {
    if (!extern_insts.empty()) {
      const std::string k = instance_key(text, 0, x);
      if (extern_insts.count(k) && !defined_insts.count(k)) continue;
    }
    if (std::find(uniq.begin(), uniq.end(), x) == uniq.end()) uniq.push_back(x);
  }
  g_instances[key] = uniq;
  return uniq;
}

// Ruby line_col (line 955): [line (1-based), column] of pos. The newline positions are indexed once per text.
IdentKey g_newlines_key;
std::vector<long> g_newlines;
std::pair<long, long> line_col(const std::string &s, long pos) {
  if (!g_newlines_key.is(s)) {
    g_newlines.clear();
    for (long k = 0; k < (long)s.size(); k++)
      if (s[(size_t)k] == '\n') g_newlines.push_back(k);
    g_newlines_key.set(s);
  }
  long lo = 0, hi = (long)g_newlines.size();
  while (lo < hi) {
    long mid = (lo + hi) / 2;
    if (g_newlines[(size_t)mid] < pos) lo = mid + 1;
    else hi = mid;
  }
  long start = lo == 0 ? 0 : g_newlines[(size_t)(lo - 1)] + 1;
  return {lo + 1, pos - start};
}

// Ruby line_start (line 980): the position of the first character of a 1-based line.
long line_start(const std::string &s, long line) {
  long i = 0;
  for (long k = 0; k < line - 1; k++) {
    long nl = str_index(s, "\n", i);
    i = nl + 1;
  }
  return i;
}

// Ruby dependent_launches (line 991): the launches whose template arguments depend on an enclosing template parameter.
struct DependentLaunch {
  std::string name, targs, dname;
  OuterTemplate outer;
  std::vector<std::vector<std::string>> insts;
  // The enclosing template is never called in the unit, so there are no instances (see dependent_launches).
  bool uninstantiated = false;
  // Ruby: d[:wrapper] (instance key => wrapper name), filled by dependent_decls
  std::vector<std::pair<std::vector<std::string>, std::string>> wrapper;
};
// The names of the template parameters of every template header in the text (`template <...>`: the last identifier of
// each parameter, without its default). An instance argument that still names one of them was not substituted.
std::set<std::string> template_param_names(const std::string &text) {
  std::set<std::string> names;
  for (long p = str_index(text, "template", 0); p >= 0; p = str_index(text, "template", p + 1)) {
    long k = p + 8;
    while (k < (long)text.size() && white_c(ch(text, k))) k += 1;
    if (k >= (long)text.size() || ch(text, k) != '<') continue;
    long close = matching_angle(text, k);
    if (close < 0) continue;
    for (const auto &part : split_top(sl(text, k + 1, close))) {
      // The declared name (a function-pointer parameter `float (*op)(float)` is named by its `(*op)`, not its last token).
      std::string nm = declared_name(strip(ruby_split_eq0(part)));
      if (!nm.empty() && ident_c((unsigned char)nm[0])) names.insert(nm);
    }
  }
  return names;
}

std::map<std::pair<long, long>, DependentLaunch> dependent_launches(const std::string &text) {
  std::map<std::pair<long, long>, DependentLaunch> out;
  long idx = 0;
  for (const auto &tl : template_launches(text)) {
    long at = idx++;
    if (tl.targs.empty()) continue;
    std::string dep;
    if (!dependent_on_template(text, tl.pos, tl.targs, dep)) continue;
    OuterTemplate outer;
    if (!enclosing_template(text, tl.pos, outer))
      refuse("template launch of " + tl.name + "<" + tl.targs + "> depends on the template parameter " + dep +
             ", which is not a parameter of a top-level template function (at line " +
             std::to_string(line_of(text, tl.pos)) + ")");
    std::vector<std::vector<std::string>> insts;
    if (outer.has_qual) insts = member_instances(outer, text);
    else insts = template_instances(outer.fname, text, {}, overload_key(outer.fname, (long)outer.names.size(), outer.parts, outer.min_parts));
    // The same instance reached from two call sites (a macro expanded twice, or written as 8/8 and 1) is one dispatch
    // specialization: integer arguments are compared by value.
    {
      std::vector<std::vector<std::string>> uniq, keys;
      for (const auto &inst : insts) {
        std::vector<std::string> key;
        for (const auto &arg : inst) {
          key.push_back(constant_key(text, tl.pos, arg));
        }
        if (std::find(keys.begin(), keys.end(), key) == keys.end()) {
          keys.push_back(key);
          uniq.push_back(inst);
        }
      }
      insts = uniq;
    }
    // A free template that the unit never calls (the explicit calls live in other units, as launch_fattn's do for
    // lightning-indexer.cu) is not instantiated here: nvcc would not compile its body, so the launch stays a dependent
    // call of the kernel (__nfcxx_cuda_launch with the kernel's template arguments), which the front end does not
    // instantiate. A template that is called (with dependent or deduced arguments) still needs its instances.
    bool uninstantiated = insts.empty() && !outer.has_qual && plain_call_sites(text, outer.fname).empty();
    if (insts.empty() && !uninstantiated)
      refuse("template launch of " + tl.name + "<" + tl.targs + "> depends on the template parameter " + dep + " of " +
             outer.fname + ": the unit has no explicit call of it with all its template arguments, so its instances are "
             "not known");
    if (uninstantiated) {
      if (called_in_unit(text, outer)) g_unresolved.insert(tl.name);
      DependentLaunch d;
      d.name = tl.name;
      d.targs = tl.targs;
      d.outer = outer;
      d.uninstantiated = true;
      d.dname = "__nfcxx_disp_" + sanitize(tl.name) + "_" + std::to_string(at);
      out[line_col(text, tl.pos)] = d;
      continue;
    }
    for (const auto &inst : insts) {
      bool ok = outer.has_pack ? (long)inst.size() >= (long)outer.names.size() - 1 : inst.size() == outer.names.size();
      if (!ok)
        refuse("template launch of " + tl.name + "<" + tl.targs + ">: a call of " + outer.fname +
               " does not give all its template arguments explicitly");
    }
    // An instance argument that still names a template parameter (cols_per_block of an enclosing switch, when the
    // call is nested in it) is not substituted: refuse it by name rather than emit a wrapper that does not compile.
    const std::set<std::string> tparams = template_param_names(text);
    for (const auto &inst : insts)
      for (const auto &arg : inst)
        for (const auto &tk : tokens_of(arg))
          if (tparams.count(tk))
            refuse("template launch of " + tl.name + "<" + tl.targs + ">: instance argument '" + arg + "' of " + outer.fname +
                   " names the template parameter " + tk + ", which is not substituted");
    outer.line = line_col(text, outer.st).first;
    DependentLaunch d;
    d.name = tl.name;
    d.targs = tl.targs;
    d.outer = outer;
    d.insts = insts;
    d.dname = "__nfcxx_disp_" + sanitize(tl.name) + "_" + std::to_string(at);
    out[line_col(text, tl.pos)] = d;
  }
  return out;
}

// C++ allows a parameter pack only last in a class template's parameter list, so the dispatch struct takes the
// non-pack parameters first and the pack after them (`template <typename T, int... Ns>`). `v` holds one entry per
// parameter, or, for an instance, the pack's values in place of its entry (`width` of them, from index `pack`).
template <class E>
static std::vector<E> disp_order(const std::vector<E> &v, long pack, size_t width) {
  if (pack < 0) return v;
  std::vector<E> out;
  for (size_t i = 0; i < (size_t)pack; i++) out.push_back(v[i]);
  for (size_t i = (size_t)pack + width; i < v.size(); i++) out.push_back(v[i]);
  for (size_t i = (size_t)pack; i < (size_t)pack + width; i++) out.push_back(v[i]);
  return out;
}

// Ruby dependent_decls (line 1017): the dispatch declarations of the dependent launches, at their enclosing templates.
std::vector<std::pair<long, std::string>> dependent_decls(std::map<std::pair<long, long>, DependentLaunch> &dl,
                                                          const std::string &orig) {
  std::vector<std::pair<long, std::string>> lines;
  // A unit may specialize a class once, so the instances are compared by their argument values: a carried constant that
  // evaluates to an argument another instance has (mmvq's calc_nwarps comparison, false) is the same specialization.
  std::set<std::vector<std::string>> declared_specs;
  for (auto &kv : dl) {
    DependentLaunch &d = kv.second;
    for (const auto &inst : d.insts) {
      std::vector<std::string> concrete;
      for (const auto &a : split_top(d.targs))
        concrete.push_back(substitute(a, d.outer.names, inst, d.outer.has_pack, d.outer.pack));
      d.wrapper.push_back({inst, template_site(d.name, join(concrete, ", "))});
    }
  }
  for (auto &kv : dl) {
    DependentLaunch &d = kv.second;
    // A launch that is never instantiated in the unit keeps the kernel's template-id (rewrite), so it has no dispatch
    // struct; its outer.line is not set, and a declaration at line 1 would name types not declared yet (mmq.cu's ggml_type).
    if (d.uninstantiated) continue;
    long at = line_start(orig, d.outer.line);
    // Ruby: d[:wrapper].values.uniq (first occurrences kept)
    std::vector<std::string> uniq_w;
    for (const auto &pr : d.wrapper)
      if (std::find(uniq_w.begin(), uniq_w.end(), pr.second) == uniq_w.end()) uniq_w.push_back(pr.second);
    for (const auto &w : uniq_w) {
      std::string decl;
      for (const auto &site : g_sites)
        if (site.wrapper == w) decl = site.decl;
      lines.push_back({at, "static void " + w + "(" + decl + ");\n"});
    }
    long pk = d.outer.has_pack ? d.outer.pack : -1;
    lines.push_back({at, "template <" + join(disp_order(d.outer.decls, pk, 1), ", ") + "> struct " + d.dname + ";\n"});
    for (const auto &inst : d.insts) {
      std::string w;
      for (const auto &pr : d.wrapper)
        if (pr.first == inst) w = pr.second;
      size_t width = inst.size() + 1 - d.outer.names.size();
      // The same launch inlined in two places (mmvq's launch lambda, one copy per case) names the same instance: one
      // explicit specialization for the unit, since a class may be specialized once.
      std::string spec = "template <> struct " + d.dname + "<" + join(disp_order(inst, pk, width), ", ") + "> { static constexpr auto fn = &" + w +
                         "; };\n";
      std::vector<std::string> spec_key{d.dname};
      for (const auto &a : disp_order(inst, pk, width)) {
        spec_key.push_back(constant_key(orig, 0, a));
      }
      if (!declared_specs.insert(spec_key).second) continue;
      lines.push_back({at, spec});
    }
  }
  return lines;
}

// A macro in the conditionals' table: a text, or a function-like macro (Ruby :function).
struct Def {
  bool is_function = false;
  std::string text;
};
typedef std::map<std::string, Def> Defs;

// Ruby globals of the rewrite: $cond_strict, $edg_launches (the --edg-launches flag).
bool g_cond_strict = false;
bool g_edg_launches = false;
bool g_exports = false;  // --exports: the device unit keeps the __device__ functions that other units can call (-flto)
std::string resolve_conditionals(const std::string &text, Defs &defs);

// Ruby rewrite (line 1037): the launch rewrite of a host unit. The output keeps the line count of the input.
std::string rewrite(const std::string &text, const std::string &orig) {
  std::string out = "#line 1 \"" + orig + "\"\n";
  long n = (long)text.size();
  long i = 0;
  // The wrapper declarations of the template launches, at file scope just before the top-level piece that holds
  // each launch: EDG rejects a linkage specification in block scope. Keyed by the piece's start index.
  std::vector<Piece> pieces = top_pieces(text);
  std::map<long, std::vector<std::string>> decls_at;
  auto add_decl = [&](long at, const std::string &line) {
    auto &v = decls_at[at];
    if (std::find(v.begin(), v.end(), line) == v.end()) v.push_back(line);
  };
  g_cond_strict = true;
  Defs no_defs;
  std::string resolved = resolve_conditionals(text, no_defs);
  g_cond_strict = false;
  g_has_kernel_text = true;
  g_kernel_text = resolved;
  auto dl = dependent_launches(resolved);
  for (const auto &tl : template_launches(text)) {
    std::string dep;
    if (dependent_on_template(text, tl.pos, tl.targs, dep)) continue;
    std::string w = template_site(tl.name, tl.targs);
    long key = 0;
    for (const auto &pc : pieces)
      if (pc.st <= tl.pos && tl.pos < pc.en) {
        key = pc.st;
        break;
      }
    std::string decl;
    for (const auto &site : g_sites)
      if (site.wrapper == w) decl = site.decl;
    add_decl(key, "static void " + w + "(" + decl + ");\n");
  }
  for (const auto &at_line : dependent_decls(dl, text)) add_decl(at_line.first, at_line.second);
  g_retry_argv = nullptr;
  std::map<long, long> dirs = directive_ends(text);
  while (i < n) {
    auto dit = decls_at.find(i);
    if (dit != decls_at.end()) {
      for (const auto &line : dit->second) out += line;
      decls_at.erase(dit);
    }
    auto dr = dirs.find(i);
    if (dr != dirs.end()) {
      // a directive ends before its newline: the newline (and the declarations of the piece after it) follow it
      long k = dr->second;
      out += sl(text, i, k);
      i = k;
      if (k < n && ch(text, k) == '\n') {
        out += "\n";
        i = k + 1;
        auto kit = decls_at.find(k);
        if (kit != decls_at.end()) {
          for (const auto &line : kit->second) out += line;
          decls_at.erase(kit);
        }
      }
      continue;
    }
    long e = skip_literal(text, i);
    if (e >= 0) {
      out += sl(text, i, e);
      i = e;
      continue;
    }
    if (sl_n(text, i, 3) == "<<<" && !(i + 3 < n && ch(text, i + 3) == '<')) {
      long line = line_col(text, i).first;
      // The kernel name is the identifier before `<<<`, or before its template argument list.
      long j = i - 1;
      while (j >= 0 && white_c(ch(text, j))) j -= 1;
      bool has_targs = false;
      std::string targs;
      long gt_at = j;
      if (ch(text, j) == '>') {
        long depth = 0;
        while (j >= 0) {
          if (ch(text, j) == '>') depth += 1;
          if (ch(text, j) == '<') depth -= 1;
          if (depth == 0) break;
          j -= 1;
        }
        targs = strip(sl(text, j + 1, gt_at));
        has_targs = true;
        j -= 1;
        while (j >= 0 && white_c(ch(text, j))) j -= 1;
      }
      long name_end = j + 1;
      long name_start = name_end;
      while (name_start > 0 && ident_c(ch(text, name_start - 1))) name_start -= 1;
      std::string name = sl(text, name_start, name_end);
      if (name.empty()) refuse("launch without a kernel name at line " + std::to_string(line));
      if (g_edg_launches && !has_targs) {
        // A launch without template arguments is left to the front end (--cuda parses it, see docs/notes/gpu.md).
        out.push_back(text[(size_t)i]);
        i += 1;
        continue;
      }
      // The same resolution as template_launches: the wrapper of this launch is named by the values of its constants.
      if (has_targs) targs = resolve_local_constants(text, targs, i);
      // The call copied so far ends with the name and its arguments: take them back out.
      long cut = (long)out.size() - (i - name_start);
      out = sl(out, 0, cut < 0 ? 0 : cut);

      // The configuration runs to the first `>>>` outside brackets.
      long k = i + 3;
      long depth = 0;
      long close_cfg = -1;
      while (k < n) {
        long e2 = skip_literal(text, k);
        if (e2 >= 0) {
          k = e2;
          continue;
        }
        int c = ch(text, k);
        if (c == '(' || c == '[' || c == '{') {
          depth += 1;
        } else if (c == ')' || c == ']' || c == '}') {
          depth -= 1;
        } else if (depth == 0 && sl_n(text, k, 3) == ">>>") {
          close_cfg = k;
          break;
        }
        k += 1;
      }
      if (close_cfg < 0) refuse("unterminated launch configuration for " + name);
      std::vector<std::string> cfg = split_config(text, i + 3, close_cfg);
      if (cfg.size() < 2 || cfg.size() > 4) refuse("launch of " + name + " needs 2 to 4 configuration items");
      while (cfg.size() < 4) cfg.push_back("0");
      if (cfg[2].empty()) cfg[2] = "0";
      if (cfg[3].empty()) cfg[3] = "0";

      long p = close_cfg + 3;
      while (p < n && white_c(ch(text, p))) p += 1;
      if (ch(text, p) != '(') refuse("launch of " + name + " without an argument list");
      long close_args = matching_paren(text, p);
      if (close_args < 0) refuse("unterminated argument list for " + name);
      std::string args = strip(sl(text, p + 1, close_args));

      long nls = 0;
      for (long q = i; q <= close_args && q < n; q++)
        if (ch(text, q) == '\n') nls += 1;
      std::string kernel = name;
      if (has_targs) {
        auto dit2 = dl.find(line_col(text, i));
        if (dit2 != dl.end() && dit2->second.uninstantiated) {
          // Never instantiated in this unit: the kernel stays the dependent template-id (see dependent_launches).
          kernel = name + "<" + targs + ">";
        } else if (dit2 != dl.end()) {
          // The pack keeps its ... (disp<Ns...> expands it inside the template body).
          const DependentLaunch &d = dit2->second;
          std::vector<std::string> tn;
          for (size_t q = 0; q < d.outer.names.size(); q++)
            tn.push_back(d.outer.has_pack && (long)q == d.outer.pack ? d.outer.names[q] + "..." : d.outer.names[q]);
          // The dispatch struct takes the pack last (see disp_order): the same order as its declaration.
          tn = disp_order(tn, d.outer.has_pack ? d.outer.pack : -1, 1);
          kernel = d.dname + "<" + join(tn, ", ") + ">::fn";
        } else {
          std::string dep;
          if (dependent_on_template(text, i, targs, dep))
            refuse("template launch of " + name + "<" + targs + "> depends on a template parameter, and its enclosing "
                   "template is not resolved in this unit (at line " + std::to_string(line) + ")");
          kernel = template_site(name, targs);
        }
      }
      out += "__nfcxx_cuda_launch(" + kernel + ", " + cfg[0] + ", " + cfg[1] + ", " + cfg[2] + ", " + cfg[3];
      if (!args.empty()) out += ", " + args;
      out += ")";
      out += std::string((size_t)nls, '\n');
      i = close_args + 1;
      continue;
    }
    out.push_back(text[(size_t)i]);
    i += 1;
  }
  // The wrappers are defined here, after the calls; each call has the declaration in its block.
  if (!g_sites.empty()) {
    out += "\n";
    for (const auto &site : g_sites) out += "static void " + site.wrapper + "(" + site.decl + ") {}\n";
  }
  return out;
}

// Ruby tokens_of (line 1911): the identifiers of a text, outside literals and comments.
std::vector<std::string> tokens_of(const std::string &s) {
  std::vector<std::string> out;
  long i = 0;
  long n = (long)s.size();
  while (i < n) {
    long e = skip_literal(s, i);
    if (e >= 0) {
      i = e;
      continue;
    }
    // comments are not code: a word in one (a `__device__` mentioned above a host function) is no token
    if (ch(s, i) == '/' && ch(s, i + 1) == '/') {
      long q = str_index(s, "\n", i);
      i = q < 0 ? n : q;
      continue;
    }
    if (ch(s, i) == '/' && ch(s, i + 1) == '*') {
      long q = str_index(s, "*/", i + 2);
      i = q < 0 ? n : q + 2;
      continue;
    }
    int c = ch(s, i);
    if (c == '_' || (c >= 65 && c <= 90) || (c >= 97 && c <= 122)) {
      long j = i;
      while (j < n && ident_c(ch(s, j))) j += 1;
      out.push_back(sl(s, i, j));
      i = j;
    } else {
      i += 1;
    }
  }
  return out;
}

// Ruby code_text (line 1948): the text with each comment replaced by blanks (its newlines kept).
std::string code_text(const std::string &s) {
  std::string out;
  long i = 0;
  long n = (long)s.size();
  while (i < n) {
    long e = skip_literal(s, i);
    if (e >= 0) {
      if (ch(s, i) == '/') {
        for (long q = i; q < e; q++) out.push_back(s[(size_t)q] == '\n' ? '\n' : ' ');
      } else {
        out += sl(s, i, e);
      }
      i = e;
      continue;
    }
    out.push_back(s[(size_t)i]);
    i += 1;
  }
  return out;
}

// Ruby code_only? (line 1968): true if s has code outside comments and whitespace.
bool code_only(const std::string &s) {
  long i = 0;
  long n = (long)s.size();
  while (i < n) {
    long e = skip_literal(s, i);
    if (e >= 0) {
      if (ch(s, i) == '/') {
        i = e;
        continue;
      }
      return true;
    }
    int c = ch(s, i);
    if (!(c == ' ' || c == '\t' || c == '\n' || c == '\r')) return true;
    i += 1;
  }
  return false;
}

// Ruby brace_is_initializer? (line 1991): a depth-0 `{` after `=` in its piece is an initializer list, not a body.
bool brace_is_initializer(const std::string &chunk) {
  // (a brace right after `=` is one also where the declarator has parentheses: `int (*const table[3])(int) = {f, g, h};`)
  const std::string head = strip(blank_comments(chunk));
  const bool after_eq = head.size() > 1 && head.back() == '=' && std::string("=!<>+-*/%&|^").find(head[head.size() - 2]) == std::string::npos;
  if (!after_eq && str_index(chunk, "(", 0) >= 0) return false;
  std::vector<std::string> toks = tokens_of(chunk);
  if (toks.empty()) return false;
  static const std::vector<std::string> kw = {"struct", "class", "union", "enum", "namespace", "template", "operator"};
  for (const auto &t : toks)
    if (std::find(kw.begin(), kw.end(), t) != kw.end()) return false;
  if (toks.front() == "extern" || toks.front() == "typedef" || toks.front() == "using") return false;
  return str_index(chunk, "=", 0) >= 0;
}

// Ruby top_pieces (line 1999): the top-level pieces of a unit. Kind "pp" (a directive) or "code"; body is true when the
// piece has a brace block at depth 0.
std::vector<Piece> top_pieces(const std::string &text) {
  std::vector<Piece> pieces;
  long n = (long)text.size();
  long i = 0;
  long start = 0;
  long depth = 0;
  bool paren0 = false;
  bool body = false;
  std::string opener;  // text of the depth-0 `{`'s chunk start, to tell namespaces and extern "C" blocks
  bool has_opener = false;
  while (i < n) {
    if (depth == 0 && ch(text, i) == '#' && !code_only(sl(text, start, i))) {
      // a directive ends at a newline that is not in a comment or literal, or after a backslash
      long k = i;
      while (k < n) {
        long e2 = skip_literal(text, k);
        if (e2 >= 0) {
          k = e2;
          continue;
        }
        if (ch(text, k) == '\n' && ch(text, k - 1) != '\\') break;
        k += 1;
      }
      pieces.push_back(Piece{i, k, "pp", false});
      i = k;
      start = k;
      continue;
    }
    long e = skip_literal(text, i);
    if (e >= 0) {
      i = e;
      continue;
    }
    int c = ch(text, i);
    if (c == '(') {
      if (depth == 0) paren0 = true;
      depth += 1;
    } else if (c == '[') {
      depth += 1;
    } else if (c == ')' || c == ']') {
      depth -= 1;
    } else if (c == '{') {
      if (depth == 0 && !brace_is_initializer(sl(text, start, i))) {
        body = true;
        // The opener is the keyword after a leading `template <...>` header: `template <typename T> struct S {...};`
        // is a struct, which ends at its `;`, not at its `}`.
        std::string head = sl(text, start, i);
        std::vector<std::string> pre = tokens_of(head);
        if (!pre.empty() && pre.front() == "template") {
          long lt = str_index(head, "<", 0);
          long gt = lt >= 0 ? matching_angle(head, lt) : -1;
          if (gt >= 0) head = sl(head, gt + 1, (long)head.size());
        }
        std::vector<std::string> tk = tokens_of(head);
        opener = tk.empty() ? std::string() : tk.front();
        has_opener = !tk.empty();
      }
      depth += 1;
    } else if (c == '}') {
      depth -= 1;
      if (depth == 0 && has_opener && (opener == "namespace" || opener == "extern")) {
        pieces.push_back(Piece{start, i + 1, "code", true});
        start = i + 1;
        paren0 = false;
        body = false;
        has_opener = false;
      } else if (depth == 0 && has_opener && !(opener == "struct" || opener == "class" || opener == "union" ||
                                               opener == "enum" || opener == "typedef" || opener == "using") &&
                 paren0) {
        pieces.push_back(Piece{start, i + 1, "code", true});
        start = i + 1;
        paren0 = false;
        body = false;
        has_opener = false;
      }
    } else if (c == ';' && depth == 0) {
      pieces.push_back(Piece{start, i + 1, "code", body});
      start = i + 1;
      paren0 = false;
      body = false;
      has_opener = false;
    }
    i += 1;
  }
  if (!strip(sl(text, start, n)).empty()) pieces.push_back(Piece{start, n, "code", body});
  return pieces;
}

// Ruby remove_words (line 2068): removes the whole words of `words` from s, outside literals and comments.
std::string remove_words(const std::string &s, const std::vector<std::string> &words) {
  std::string out;
  long i = 0;
  long n = (long)s.size();
  while (i < n) {
    long e = skip_literal(s, i);
    if (e >= 0) {
      out += sl(s, i, e);
      i = e;
      continue;
    }
    const std::string *hit = nullptr;
    for (const auto &w : words)
      if (word_at(s, i, w)) {
        hit = &w;
        break;
      }
    if (hit) {
      i += (long)hit->size();
      while (i < n && (ch(s, i) == ' ' || ch(s, i) == '\t')) i += 1;
      continue;
    }
    out.push_back(s[(size_t)i]);
    i += 1;
  }
  return out;
}

// Ruby function_name (line 2091): the identifier before the first `(` (outside comments and literals); "" when none.
std::string function_name(const std::string &text) {
  long paren = -1;
  long i = 0;
  long n = (long)text.size();
  while (i < n) {
    long e = skip_literal(text, i);
    if (e >= 0) {
      i = e;
      continue;
    }
    if (ch(text, i) == '(') {
      paren = i;
      break;
    }
    i += 1;
  }
  if (paren < 0) return std::string();  // Ruby nil: callers compare it to a name, which never equals nil
  std::string head = strip(sl(text, 0, paren));
  std::string rev;
  for (size_t k = head.size(); k-- > 0;) {
    if (!ident_c((unsigned char)head[k])) break;
    rev.push_back(head[k]);
  }
  std::reverse(rev.begin(), rev.end());
  return rev;
}

// Ruby $incdirs (line 2120): the -I directories of the driver.
std::vector<std::string> g_incdirs;
// The -D and -U options of the driver: the host compile gets them, so the device pass must see them too (its
// conditionals resolve against them; an undefined name would be taken as false).
std::vector<std::string> g_user_defines;
std::vector<std::string> g_user_undefs;

// Ruby system_path? (line 2123): the toolkit and system prefixes are never inlined.
bool system_path(const std::string &path) {
  std::string p = path;
  // NFCXX_SYSTEM_PATHS: extra prefixes that are system directories (the driver sets it to a CUDA_HOME-shaped directory
  // unpacked from PyPI wheels, scripts/fetch-cudart-wheel.sh), separated by ':'.
  if (const char *extra = std::getenv("NFCXX_SYSTEM_PATHS")) {
    std::string list = extra;
    size_t start = 0;
    while (start <= list.size()) {
      size_t end = list.find(':', start);
      if (end == std::string::npos) end = list.size();
      std::string prefix = list.substr(start, end - start);
      if (!prefix.empty() && p.compare(0, prefix.size(), prefix) == 0) return true;
      start = end + 1;
    }
  }
  // lib/cuda/host holds the host shims (cub/cub.cuh): the device unit has their definitions, so they are not inlined.
  return p.compare(0, 5, "/usr/") == 0 || p.compare(0, 5, "/opt/") == 0 || p.compare(0, 16, "/usr/local/cuda/") == 0 ||
         p.find("/lib/vulkan/") != std::string::npos ||   // the CUDA runtime on Vulkan
         (p.find("/lib/cuda/host/") != std::string::npos &&
          p.find("/lib/cuda/host/cub/device/device_select.cuh") == std::string::npos &&   // they have kernels (see there)
          p.find("/lib/cuda/host/cub/device/device_scan_op.cuh") == std::string::npos);
}

// Ruby find_include (line 2128): the file a quoted or angle-bracket include names, when it exists and is not a system path.
bool find_include(const std::string &dir, const std::string &name, bool quoted, std::string &path_out);

// Ruby expand_includes (line 2135): the quoted local includes of a unit are expanded in place (once per file).
std::string expand_includes(const std::string &text, const std::string &dir, int depth,
                            std::map<std::string, bool> &seen);
std::string strip_launch_bounds(const std::string &s);
std::string blank_comments(const std::string &s);

// A launch of one of two kernels, `(c ? a<4> : a<2>)<<<cfg>>>(args);`, becomes a launch in each branch of an `if`, which
// the launch rewrite and the search for template instances read. Only one branch runs, so cfg and args are evaluated once.
// The first copy of `<<<cfg>>>(args)` is on one line, so that the lines after keep their numbers. Only a whole statement of
// this shape is rewritten; any other is left to the launch rewrite, which refuses it.
std::string split_choice_launches(const std::string &text) {
  const std::string code = blank_comments(text);
  const long n = (long)code.size();
  // The brackets of the file, by the position of either end; the top-level '?' of each '(' and the ':' that answers it.
  std::map<long, long> open_of, close_of;
  std::vector<long> open, launches;
  for (long i = 0; i < n;) {
    const long e = skip_literal(code, i);
    if (e >= 0) { i = e; continue; }
    const char c = code[(size_t)i];
    if (c == '(' || c == '[' || c == '{') open.push_back(i);
    else if ((c == ')' || c == ']' || c == '}') && !open.empty()) {
      open_of[i] = open.back();
      close_of[open.back()] = i;
      open.pop_back();
    }
    if (code.compare((size_t)i, 3, "<<<") == 0 && !(i + 3 < n && code[(size_t)i + 3] == '<')) launches.push_back(i);
    i++;
  }
  auto back = [&](long j) { while (j >= 0 && white_c(code[(size_t)j])) j--; return j; };
  auto kernel_name = [](const std::string &k) {
    size_t i = 0;
    while (i < k.size() && (ident_c(k[i]) || k[i] == ':')) i++;
    return i > 0 && (i == k.size() || (k[i] == '<' && k.back() == '>'));
  };
  std::string out;
  long last = 0;
  for (const long at : launches) {
    const long close = back(at - 1);
    if (close < 0 || code[(size_t)close] != ')' || !open_of.count(close)) continue;
    const long lp = open_of[close];
    if (lp < last) continue;
    // The statement starts here: not a call that returns a kernel, `f()<<<`.
    const long prev = back(lp - 1);
    long word = prev;
    while (word >= 0 && ident_c(code[(size_t)word])) word--;
    const std::string before = prev < 0 ? std::string() : code.substr((size_t)word + 1, (size_t)(prev - word));
    if (!(prev < 0 || std::string(";{})").find(code[(size_t)prev]) != std::string::npos || before == "else" || before == "do")) continue;
    long q = -1, colon = -1;
    int depth = 0;
    for (long i = lp + 1; i < close; i++) {
      const long e = skip_literal(code, i);
      if (e >= 0) { i = e - 1; continue; }
      const char c = code[(size_t)i];
      if (close_of.count(i)) { i = close_of[i]; continue; }
      if (c == ':' && (code[(size_t)i + 1] == ':' || code[(size_t)i - 1] == ':')) continue;
      if (c == '?') { if (q < 0) q = i; depth++; }
      else if (c == ':' && depth > 0 && --depth == 0) { colon = i; break; }
    }
    if (q < 0 || colon < 0) continue;
    const std::string cond = text.substr((size_t)lp + 1, (size_t)(q - lp - 1));
    const std::string a = strip(code.substr((size_t)q + 1, (size_t)(colon - q - 1)));
    const std::string b = strip(code.substr((size_t)colon + 1, (size_t)(close - colon - 1)));
    if (!kernel_name(a) || !kernel_name(b)) continue;
    long end = -1;  // the ')' of the arguments: after the first `>>>` outside brackets
    for (long i = at + 3; i + 3 <= n; i++) {
      const long e = skip_literal(code, i);
      if (e >= 0) { i = e - 1; continue; }
      if (close_of.count(i)) { i = close_of[i]; continue; }
      if (code[(size_t)i] == ';') break;
      if (code.compare((size_t)i, 3, ">>>") == 0) {
        long j = i + 3;
        while (j < n && white_c(code[(size_t)j])) j++;
        if (j < n && code[(size_t)j] == '(' && close_of.count(j)) end = close_of[j];
        break;
      }
    }
    if (end < 0) continue;
    long semi = end + 1;
    while (semi < n && white_c(code[(size_t)semi])) semi++;
    if (semi >= n || code[(size_t)semi] != ';') continue;
    std::string call = code.substr((size_t)at, (size_t)(end + 1 - at));
    if (call.find('#') != std::string::npos) continue;  // a directive inside the launch cannot go on one line
    for (char &c : call)
      if (c == '\n' || c == '\\') c = ' ';
    // The lines of the replaced `(c ? a : b)` are those of cond; the others are made up for.
    const long lines = std::count(text.begin() + lp, text.begin() + at, '\n') - std::count(cond.begin(), cond.end(), '\n');
    out += sl(text, last, lp) + "do { if (" + cond + ") " + a + call + "; else " + b + std::string((size_t)lines, '\n') +
           sl(text, at, end + 1) + "; } while (0)";
    last = end + 1;
  }
  return out + sl(text, last, n);
}

// A macro that only stands for qualifiers, `#define X_HD __host__ __device__`, hides them from the passes that pick the
// device unit's functions by those words, so every use of X_HD is replaced by the qualifiers. A definition under an
// `#if` counts whichever branch it is in (the empty host branch next to it is ignored).
std::string expand_qualifier_macros(const std::string &text) {
  std::map<std::string, std::string> macros;
  const std::vector<Piece> pieces = top_pieces(text);
  for (const auto &pc : pieces) {
    if (pc.kind != "pp") continue;
    std::string d = strip(blank_comments(sl(text, pc.st, pc.en)));
    d = strip(d.substr(1));
    if (d.compare(0, 6, "define") != 0) continue;
    const std::vector<std::string> toks = tokens_of(d.substr(6));
    if (toks.size() < 2) continue;
    bool device = false, only = true;
    std::string body;
    for (size_t i = 1; i < toks.size(); i++) {
      const std::string &w = toks[i];
      if (w == "__device__") device = true;
      else if (w != "__host__" && w != "__forceinline__" && w != "inline" && w != "static" && w != "constexpr") only = false;
      body += (i > 1 ? " " : "") + w;
    }
    if (only && device) macros[toks[0]] = body;
  }
  if (macros.empty()) return text;
  std::string out;
  long last = 0;
  size_t next_pp = 0;
  const long n = (long)text.size();
  for (long i = 0; i < n;) {
    while (next_pp < pieces.size() && (pieces[next_pp].kind != "pp" || pieces[next_pp].en <= i)) next_pp++;
    if (next_pp < pieces.size() && pieces[next_pp].st <= i) { i = pieces[next_pp].en; continue; }
    const long e = skip_literal(text, i);
    if (e >= 0) { i = e; continue; }
    if (!ident_c(ch(text, i))) { i++; continue; }
    long j = i;
    while (j < n && ident_c(ch(text, j))) j++;
    const auto it = macros.find(sl(text, i, j));
    if (it != macros.end()) {
      out += sl(text, last, i) + it->second;
      last = j;
    }
    i = j;
  }
  return out + sl(text, last, n);
}

std::string dynamic_shared_rewrite(const std::string &s);
bool g_device_mode = false;  // Ruby $device
bool g_hip_mode = false;     // --hip: included headers keep their text (no launch-bounds or dynamic-shared rewrite)
bool g_launch_bounds_used = false;  // a kernel body of the device unit got a __nfcxx_launch_bounds call

// Ruby CondUnsupported (line 2179): a conditional the evaluator does not handle.
struct CondUnsupported {
  std::string msg;
};
[[noreturn]] void cond_fail(const std::string &msg) { throw CondUnsupported{msg}; }

// The device pass __CUDA_ARCH__ follows the target: NFCXX_SM (sm_120 -> 1200), default 750.
int device_cuda_arch() {
  const char *sm = std::getenv("NFCXX_SM");
  if (!sm || !*sm) return 750;
  int v = std::atoi(sm);
  return v > 0 ? v * 10 : 750;
}

// Ruby DEVICE_PASS_MACROS (line 2192).
const std::vector<std::pair<std::string, std::string>> DEVICE_PASS_MACROS = {
    {"__CUDACC__", "1"}, {"__NVCC__", "1"}, {"__CUDA_ARCH__", ""}, {"__cplusplus", "201703"}};


// Ruby $cond_strict (see g_cond_strict above): a name the unit does not define is an unsupported conditional.

// Ruby cond token: kind :num (value) or :id / :op (text).
struct CondTok {
  int kind;  // 0 = num, 1 = id, 2 = op
  long long value;
  std::string text;
};

// Ruby cond_tokens (line 2194).
std::vector<CondTok> cond_tokens(const std::string &s, long line) {
  std::vector<CondTok> toks;
  long i = 0;
  long n = (long)s.size();
  while (i < n) {
    int c = ch(s, i);
    if (white_c(c)) {
      i += 1;
    } else if (ident_c(c)) {
      long j = i;
      while (j < n && ident_c(ch(s, j))) j += 1;
      std::string w = sl(s, i, j);
      if (c >= 48 && c <= 57) {
        while (!w.empty() && std::string("uUlL").find(w.back()) != std::string::npos) w.pop_back();
        long long v;
        if (w.size() > 2 && w[0] == '0' && (w[1] == 'x' || w[1] == 'X')) v = std::strtoll(w.c_str() + 2, nullptr, 16);
        else v = std::strtoll(w.c_str(), nullptr, 10);
        toks.push_back(CondTok{0, v, ""});
      } else {
        toks.push_back(CondTok{1, 0, w});
      }
      i = j;
    } else {
      std::string two = i + 1 < n ? sl(s, i, i + 2) : std::string();
      static const std::vector<std::string> twos = {"&&", "||", "==", "!=", "<=", ">=", "<<", ">>"};
      if (std::find(twos.begin(), twos.end(), two) != twos.end()) {
        toks.push_back(CondTok{2, 0, two});
        i += 2;
      } else if (c != 0 && std::string("!~+-*/%<>&|^()?:,").find((char)c) != std::string::npos) {
        toks.push_back(CondTok{2, 0, std::string(1, (char)c)});
        i += 1;
      } else {
        cond_fail("unsupported character in #if at line " + std::to_string(line));
      }
    }
  }
  return toks;
}

// The state of a #if expression reader (Ruby: st = { toks:, pos: }).
struct CondState {
  std::vector<CondTok> toks;
  size_t pos = 0;
};

bool cond_peek(const CondState &st, const std::string &x) {
  if (st.pos >= st.toks.size()) return false;
  const CondTok &t = st.toks[st.pos];
  return t.kind == 2 && t.text == x;
}
bool cond_peek_any(const CondState &st) { return st.pos < st.toks.size(); }

long long cond_eval(const std::string &s, const Defs &defs, long line, int depth);
long long cond_expr(CondState &st, const Defs &defs, long line, int depth);
long long cond_binary(CondState &st, const Defs &defs, long line, int depth, int level);
long long cond_unary(CondState &st, const Defs &defs, long line, int depth);

// Ruby cond_eval (line 2232): evaluates a #if expression.
long long cond_eval(const std::string &s, const Defs &defs, long line, int depth) {
  if (depth > 16) cond_fail("#if nesting too deep at line " + std::to_string(line));
  CondState st;
  st.toks = cond_tokens(s, line);
  long long v = cond_expr(st, defs, line, depth);
  if (st.pos != st.toks.size()) cond_fail("unsupported #if expression at line " + std::to_string(line));
  return v;
}

// Ruby cond_expr (line 2247): the conditional operator.
long long cond_expr(CondState &st, const Defs &defs, long line, int depth) {
  long long c = cond_binary(st, defs, line, depth, 0);
  if (!cond_peek(st, "?")) return c;
  st.pos += 1;
  long long a = cond_expr(st, defs, line, depth);
  if (!cond_peek(st, ":")) cond_fail("expected ':' in #if at line " + std::to_string(line));
  st.pos += 1;
  long long b = cond_expr(st, defs, line, depth);
  return c != 0 ? a : b;
}

// Ruby COND_LEVELS (line 2259): binary operators by precedence, lowest first.
const std::vector<std::vector<std::string>> COND_LEVELS = {
    {"||"}, {"&&"}, {"|"}, {"^"}, {"&"}, {"==", "!="}, {"<", ">", "<=", ">="}, {"<<", ">>"}, {"+", "-"}, {"*", "/", "%"}};

// Ruby cond_binary (line 2261).
long long cond_binary(CondState &st, const Defs &defs, long line, int depth, int level) {
  if (level >= (int)COND_LEVELS.size()) return cond_unary(st, defs, line, depth);
  long long l = cond_binary(st, defs, line, depth, level + 1);
  while (true) {
    if (st.pos >= st.toks.size()) break;
    const CondTok &t = st.toks[st.pos];
    if (!(t.kind == 2 && std::find(COND_LEVELS[(size_t)level].begin(), COND_LEVELS[(size_t)level].end(), t.text) !=
                             COND_LEVELS[(size_t)level].end()))
      break;
    std::string op = t.text;
    st.pos += 1;
    if (op == "||") {
      long long r = cond_binary(st, defs, line, depth, level + 1);
      l = (l != 0 || r != 0) ? 1 : 0;
    } else if (op == "&&") {
      long long r = cond_binary(st, defs, line, depth, level + 1);
      l = (l != 0 && r != 0) ? 1 : 0;
    } else {
      long long r = cond_binary(st, defs, line, depth, level + 1);
      if (op == "|") l = l | r;
      else if (op == "^") l = l ^ r;
      else if (op == "&") l = l & r;
      else if (op == "==") l = l == r ? 1 : 0;
      else if (op == "!=") l = l != r ? 1 : 0;
      else if (op == "<") l = l < r ? 1 : 0;
      else if (op == ">") l = l > r ? 1 : 0;
      else if (op == "<=") l = l <= r ? 1 : 0;
      else if (op == ">=") l = l >= r ? 1 : 0;
      else if (op == "<<") l = l << r;
      else if (op == ">>") l = l >> r;
      else if (op == "+") l = l + r;
      else if (op == "-") l = l - r;
      else if (op == "*") l = l * r;
      else if (op == "/") {
        if (r == 0) cond_fail("division by zero in #if at line " + std::to_string(line));
        l = l / r;
      } else if (op == "%") {
        if (r == 0) cond_fail("division by zero in #if at line " + std::to_string(line));
        l = l % r;
      }
    }
  }
  return l;
}

// Ruby cond_unary (line 2300).
long long cond_unary(CondState &st, const Defs &defs, long line, int depth) {
  if (!cond_peek_any(st)) cond_fail("unexpected end of #if expression at line " + std::to_string(line));
  const CondTok t = st.toks[st.pos];
  if (t.kind == 2 && t.text == "!") {
    st.pos += 1;
    return cond_unary(st, defs, line, depth) == 0 ? 1 : 0;
  }
  if (t.kind == 2 && t.text == "-") {
    st.pos += 1;
    return -cond_unary(st, defs, line, depth);
  }
  if (t.kind == 2 && t.text == "+") {
    st.pos += 1;
    return cond_unary(st, defs, line, depth);
  }
  if (t.kind == 2 && t.text == "~") {
    st.pos += 1;
    return ~cond_unary(st, defs, line, depth);
  }
  if (t.kind == 2 && t.text == "(") {
    st.pos += 1;
    long long v = cond_expr(st, defs, line, depth);
    if (!cond_peek(st, ")")) cond_fail("expected ')' in #if at line " + std::to_string(line));
    st.pos += 1;
    return v;
  }
  if (t.kind == 0) {
    st.pos += 1;
    return t.value;
  }
  if (t.kind == 1 && t.text == "defined") {
    st.pos += 1;
    bool paren = cond_peek(st, "(");
    if (paren) st.pos += 1;
    if (!(st.pos < st.toks.size() && st.toks[st.pos].kind == 1))
      cond_fail("defined without a name at line " + std::to_string(line));
    std::string name = st.toks[st.pos].text;
    st.pos += 1;
    if (paren) {
      if (!cond_peek(st, ")")) cond_fail("expected ')' after defined at line " + std::to_string(line));
      st.pos += 1;
    }
    return defs.count(name) ? 1 : 0;
  }
  if (t.kind == 1) {
    st.pos += 1;
    if (cond_peek(st, "(")) {
      // a call of a function-like macro or an unknown function: 0, with its arguments skipped
      st.pos += 1;
      long nest = 1;
      while (nest > 0) {
        if (!cond_peek_any(st)) cond_fail("unbalanced parentheses in #if at line " + std::to_string(line));
        const CondTok &u = st.toks[st.pos];
        if (u.kind == 2 && u.text == "(") nest += 1;
        if (u.kind == 2 && u.text == ")") nest -= 1;
        st.pos += 1;
      }
      return 0;
    }
    auto it = defs.find(t.text);
    // The host analysis keeps both branches of a condition on a name the unit does not define (it may come from a
    // system header): the device pass refuses it (see g_cond_strict).
    if (it == defs.end() && g_cond_strict) cond_fail("#if names " + t.text + ", which the unit does not define (line " + std::to_string(line) + ")");
    if (it == defs.end() || it->second.is_function) return 0;
    return cond_eval(it->second.text, defs, line, depth + 1);
  }
  cond_fail("unsupported #if expression at line " + std::to_string(line));
}

// Ruby split("\n", -1): every line, including empty ones at the end.
std::vector<std::string> split_lines_keep(const std::string &text) {
  std::vector<std::string> out;
  size_t start = 0;
  while (true) {
    size_t p = text.find('\n', start);
    if (p == std::string::npos) {
      out.push_back(text.substr(start));
      break;
    }
    out.push_back(text.substr(start, p - start));
    start = p + 1;
  }
  return out;
}

// Ruby lstrip (ASCII whitespace), rstrip.
std::string lstrip_str(const std::string &s) {
  size_t a = 0;
  while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\n' || s[a] == '\v' || s[a] == '\f' || s[a] == '\r' || s[a] == '\0')) a += 1;
  return s.substr(a);
}

// Ruby split(" ")[0].to_s: the first whitespace-separated word, "" when there is none.
std::string first_word(const std::string &s) {
  size_t a = 0;
  while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\n' || s[a] == '\v' || s[a] == '\f' || s[a] == '\r')) a += 1;
  size_t b = a;
  while (b < s.size() && !(s[b] == ' ' || s[b] == '\t' || s[b] == '\n' || s[b] == '\v' || s[b] == '\f' || s[b] == '\r')) b += 1;
  return s.substr(a, b - a);
}

// Ruby strip_comments_line (line 2365): a line without its comments.
std::string strip_comments_line(const std::string &v) {
  std::string out;
  long i = 0;
  long n = (long)v.size();
  while (i < n) {
    if (ch(v, i) == '/' && ch(v, i + 1) == '/') {
      break;
    } else if (ch(v, i) == '/' && ch(v, i + 1) == '*') {
      long e = str_index(v, "*/", i + 2);
      if (e < 0) break;
      out += " ";
      i = e + 2;
    } else {
      out.push_back(v[(size_t)i]);
      i += 1;
    }
  }
  return out;
}

// Ruby resolve_conditionals (line 2384): the conditionals of a unit. A conditional that cannot be evaluated is kept
// with its branches; the other conditional lines are blanked, so the line count does not change.
std::string resolve_conditionals(const std::string &text, Defs &defs) {
  std::vector<std::string> out;
  struct Frame {
    bool parent, taken, kept;
  };
  std::vector<Frame> stack;
  bool active = true;
  bool has_pending = false;
  std::string pending;
  long lineno = 0;
  for (const std::string &raw : split_lines_keep(text)) {
    lineno += 1;
    std::string line = raw;
    if (has_pending) {
      // the joined line is one output line: a newline here would shift every later line (launches are keyed by line)
      line = pending + " " + raw;
      has_pending = false;
    }
    if (!line.empty() && line.back() == '\\') {
      pending = line.substr(0, line.size() - 1);
      has_pending = true;
      out.push_back("");
      continue;
    }
    std::string s = lstrip_str(line);
    if (s.empty() || s[0] != '#') {
      out.push_back(active ? line : "");
      continue;
    }
    std::string d = lstrip_str(s.substr(1));
    std::string name;
    size_t k = 0;
    while (k < d.size() && ident_c((unsigned char)d[k])) {
      name += d[k];
      k += 1;
    }
    std::string rest = strip(k <= d.size() ? d.substr(k) : std::string());
    if (name == "if" || name == "ifdef" || name == "ifndef") {
      bool parent = active;
      try {
        bool cond;
        if (name == "if") {
          cond = parent ? cond_eval(rest, defs, lineno, 0) != 0 : false;
        } else {
          std::string nm = first_word(rest);
          cond = parent ? (defs.count(nm) > 0) == (name == "ifdef") : false;
        }
        stack.push_back(Frame{parent, cond, false});
        active = parent && cond;
        out.push_back("");
      } catch (CondUnsupported &) {
        stack.push_back(Frame{parent, true, true});
        active = parent;
        out.push_back(parent ? line : "");
      }
    } else if (name == "elif") {
      if (stack.empty()) refuse("#elif without #if at line " + std::to_string(lineno));
      Frame &fr = stack.back();
      if (fr.kept) {
        out.push_back(fr.parent ? line : "");
      } else if (fr.taken) {
        active = false;
        out.push_back("");
      } else {
        try {
          bool cond = fr.parent ? cond_eval(rest, defs, lineno, 0) != 0 : false;
          fr.taken = cond;
          active = fr.parent && cond;
          out.push_back("");
        } catch (CondUnsupported &) {
          fr.kept = true;
          fr.taken = true;
          active = fr.parent;
          out.push_back(fr.parent ? line : "");
        }
      }
    } else if (name == "else") {
      if (stack.empty()) refuse("#else without #if at line " + std::to_string(lineno));
      Frame &fr = stack.back();
      if (fr.kept) {
        out.push_back(fr.parent ? line : "");
      } else {
        active = fr.parent && !fr.taken;
        fr.taken = true;
        out.push_back("");
      }
    } else if (name == "endif") {
      if (stack.empty()) refuse("#endif without #if at line " + std::to_string(lineno));
      Frame fr = stack.back();
      stack.pop_back();
      active = fr.parent;
      out.push_back(fr.kept && fr.parent ? line : "");
    } else if (name == "define") {
      if (active) {
        std::string mname;
        size_t j = 0;
        while (j < rest.size() && ident_c((unsigned char)rest[j])) {
          mname += rest[j];
          j += 1;
        }
        if (j < rest.size() && rest[j] == '(') {
          Def df;
          df.is_function = true;
          defs[mname] = df;
        } else {
          // the value without its comment: `#define CUDART_HMAX 11070 // CUDA 11.7` is 11070
          Def df;
          df.text = strip(strip_comments_line(j <= rest.size() ? rest.substr(j) : std::string()));
          defs[mname] = df;
        }
      }
      out.push_back(active ? line : "");
    } else if (name == "undef") {
      if (active) defs.erase(first_word(rest));
      out.push_back(active ? line : "");
    } else {
      out.push_back(active ? line : "");
    }
  }
  if (!stack.empty()) refuse("#if without #endif");
  std::string joined;
  for (size_t x = 0; x < out.size(); x++) {
    if (x) joined += "\n";
    joined += out[x];
  }
  return joined;
}

// The text with the parameter lists of its leading `template <...>` heads blanked: what a declaration declares is after them.
std::string blank_template_params(std::string t) {
  long i = 0;
  for (;;) {
    while (i < (long)t.size() && white_c(ch(t, i))) i += 1;
    if (sl_n(t, i, 8) != "template" || ident_c(ch(t, i + 8))) return t;
    long k = i + 8;
    while (k < (long)t.size() && white_c(ch(t, k))) k += 1;
    if (ch(t, k) != '<') return t;
    long depth = 0, paren = 0, e = k;
    for (; e < (long)t.size(); e++) {
      const int c = ch(t, e);
      if (c == '(' || c == '[' || c == '{') paren += 1;
      else if (c == ')' || c == ']' || c == '}') paren -= 1;
      else if (paren == 0 && c == '<') depth += 1;
      else if (paren == 0 && c == '>' && --depth == 0) break;
    }
    if (e >= (long)t.size()) return t;
    for (long x = k + 1; x < e; x++)
      if (t[x] != '\n') t[x] = ' ';
    i = e + 1;
  }
}
// Ruby tag_after (line 2498): the identifier written right after the first whole-word occurrence of kw, or "" (nil).
std::string tag_after_plain(const std::string &t, const std::string &kw);
// `struct a::b {` names b (a definition, or an explicit specialization, of a member of a).
std::string tag_after(const std::string &t, const std::string &kw) {
  const std::string tag = tag_after_plain(t, kw);
  if (tag.empty()) return tag;
  for (long i = 0; (i = str_index(t, tag, i)) >= 0; i += 1) {
    if (i > 0 && ident_c(ch(t, i - 1))) continue;
    std::string last = tag;
    long k = i + (long)tag.size();
    while (sl_n(t, k, 2) == "::" && ident_c(ch(t, k + 2))) {
      long b = k + 2;
      k = b;
      while (k < (long)t.size() && ident_c(ch(t, k))) k += 1;
      last = sl(t, b, k);
    }
    return last;
  }
  return tag;
}
std::string tag_after_plain(const std::string &t, const std::string &kw) {
  long i = 0;
  while (true) {
    long j = str_index(t, kw, i);
    if (j < 0) break;
    long k = j + (long)kw.size();
    bool whole = (j == 0 || !ident_c(ch(t, j - 1))) && (k >= (long)t.size() || !ident_c(ch(t, k)));
    if (whole) {
      while (k < (long)t.size() && white_c(ch(t, k))) k += 1;
      // Attribute specifiers between the keyword and the tag do not name anything: alignas(N), __align__(N) and
      // __attribute__((...)) are skipped with their argument lists (`struct alignas(sizeof(T)*4) vec4 {...}`).
      for (;;) {
        long a = k;
        while (a < (long)t.size() && ident_c(ch(t, a))) a += 1;
        std::string w = sl(t, k, a);
        if (w != "alignas" && w != "__align__" && w != "__builtin_align__" && w != "__attribute__" && w != "__declspec") break;
        k = a;
        while (k < (long)t.size() && white_c(ch(t, k))) k += 1;
        if (!(k < (long)t.size() && ch(t, k) == '(')) return std::string();
        long close = matching_paren(t, k);
        if (close < 0) return std::string();
        k = close + 1;
        while (k < (long)t.size() && white_c(ch(t, k))) k += 1;
      }
      if (!(k < (long)t.size() && ident_c(ch(t, k)) && !(ch(t, k) >= 48 && ch(t, k) <= 57))) return std::string();
      long e = k;
      while (e < (long)t.size() && ident_c(ch(t, e))) e += 1;
      return sl(t, k, e);
    }
    i = k;
  }
  return std::string();
}

// Ruby enum_enumerators (line 2517): the enumerators of the enum keyword's own braces.
std::vector<std::string> enum_enumerators(const std::string &t) {
  long e0 = str_index(t, "enum", 0);
  long open = str_index(t, "{", e0 < 0 ? 0 : e0);
  std::vector<std::string> names;
  if (open < 0) return names;
  long close = matching_brace(t, open);
  std::string body = sl(t, open + 1, close < 0 ? (long)t.size() : close);
  // Ruby body.split(","): empty trailing fields are dropped
  std::vector<std::string> items;
  size_t start = 0;
  while (true) {
    size_t q = body.find(',', start);
    if (q == std::string::npos) {
      items.push_back(body.substr(start));
      break;
    }
    items.push_back(body.substr(start, q - start));
    start = q + 1;
  }
  while (!items.empty() && items.back().empty()) items.pop_back();
  for (const auto &item : items) {
    std::vector<std::string> first = tokens_of(ruby_split_eq0(item));
    if (!first.empty()) names.push_back(first.front());
  }
  return names;
}


// Ruby function_head? (line 2557): a head with a `(` before any `=`, before the first brace.
bool function_head(const std::string &t) {
  long b = str_index(t, "{", 0);
  std::string src = b < 0 ? t : sl(t, 0, b);
  // Attribute specifiers (alignas(N), __align__(N), __attribute__((...)), __declspec(...)) are not parameter lists:
  // `template <typename T> struct alignas(sizeof(T)*4) vec4 {...}` is a struct, not a function.
  std::string h;
  for (long i = 0; i < (long)src.size();) {
    if (ident_c(ch(src, i)) && (i == 0 || !ident_c(ch(src, i - 1)))) {
      long e = i;
      while (e < (long)src.size() && ident_c(ch(src, e))) e += 1;
      std::string w = sl(src, i, e);
      long p = e;
      while (p < (long)src.size() && white_c(ch(src, p))) p += 1;
      if ((w == "alignas" || w == "__align__" || w == "__builtin_align__" || w == "__attribute__" || w == "__declspec") && p < (long)src.size() &&
          ch(src, p) == '(') {
        long close = matching_paren(src, p);
        if (close < 0) return true;
        i = close + 1;
        continue;
      }
      h += sl(src, i, e);
      i = e;
      continue;
    }
    h += ch(src, i);
    i += 1;
  }
  long lp = str_index(h, "(", 0);
  if (lp < 0) return false;
  long eq = str_index(h, "=", 0);
  return !(eq >= 0 && eq < lp);
}

// Ruby device_constant_decl? (line 2567): a host const or constexpr declaration that device code may read as a value.
// A constexpr one always has its value at compile time, whatever its initializer calls.
bool device_constant_decl(const std::string &t, bool is_constexpr = false) {
  long eq = str_index(t, "=", 0);
  long cut = (long)t.size();
  for (long c : {eq, str_index(t, "[", 0), str_index(t, ";", 0)})
    if (c >= 0 && c < cut) cut = c;
  std::string head = sl(t, 0, cut);
  if (head.find('&') != std::string::npos || head.find('*') != std::string::npos) return false;
  if (is_constexpr) return true;
  if (eq < 0 || eq >= (long)t.size()) return true;
  std::string init = sl(t, eq + 1, (long)t.size());
  long semi = str_index(init, ";", 0);
  if (semi >= 0) init = sl(init, 0, semi);
  if (init.find('&') != std::string::npos) return false;
  if (!strip(init).empty() && strip(init)[0] == '*') return false;
  if (init.find('*') != std::string::npos && init.find('(') != std::string::npos) return false;
  long i = 0;
  while ((i = str_index(init, "(", i)) >= 0) {
    long j = i - 1;
    while (j >= 0 && white_c(ch(init, j))) j -= 1;
    long word_end = j;
    while (j >= 0 && ident_c(ch(init, j))) j -= 1;
    std::string word = word_end > j ? sl(init, j + 1, word_end + 1) : std::string();
    if (!word.empty() && !(word == "sizeof" || word == "alignof" || word == "decltype" || word == "static_cast")) return false;
    i += 1;
  }
  return true;
}

// Ruby linkage_block (line 2594): the braces of an `extern "C" {` or `namespace n {` piece, or false.
bool linkage_block(const std::string &t, long &open_out, long &close_out) {
  long f = 0;
  while (f < (long)t.size() && white_c(ch(t, f))) f += 1;
  std::string s = sl(t, f, (long)t.size());
  // `namespace {` and `namespace` with its name or brace on the next line too
  const bool ns = s.compare(0, 9, "namespace") == 0 && !ident_c(ch(s, 9));
  if (!(s.compare(0, 8, "extern \"") == 0 || ns)) return false;
  long b = str_index(s, "{", 0);
  if (b < 0) return false;
  std::string h = sl(s, 0, b);
  if (h.find('(') != std::string::npos || h.find('=') != std::string::npos || h.find(';') != std::string::npos) return false;
  long open = f + b;
  long close = matching_brace(t, open);
  if (close < 0) return false;
  open_out = open;
  close_out = close;
  return true;
}

// Ruby namespace_opened? (line 2609).
bool namespace_opened(const std::string &opener, const std::string &ns) {
  std::string key = "namespace " + ns;
  long i = str_index(opener, key, 0);
  if (i < 0) return false;
  std::string rest = sl(opener, i + (long)key.size(), (long)opener.size());
  size_t j = 0;
  while (j < rest.size() && white_c((unsigned char)rest[j])) j += 1;
  return j < rest.size() && rest[j] == '{';
}

// A unit piece: a top-level piece with its wrap (the opener and closer of the linkage or namespace blocks around it).
struct UnitPiece {
  long st, en;
  std::string kind;
  bool body;
  bool has_wrap = false;
  std::string wo, wc;
};

// Ruby flatten_linkage (line 2623): the linkage and namespace blocks with device code are cut into their own pieces.
std::vector<UnitPiece> flatten_linkage(const std::string &text, const std::vector<UnitPiece> &raw) {
  std::vector<UnitPiece> out;
  for (const auto &pc : raw) {
    std::string t = sl(text, pc.st, pc.en);
    long open = 0, close = 0;
    bool blk = pc.kind != "pp" && pc.body && linkage_block(t, open, close);
    if (!blk) {
      out.push_back(pc);
      continue;
    }
    std::string inner = sl(t, open + 1, close);
    long base = pc.st + open + 1;
    std::vector<UnitPiece> sub;
    for (const auto &q : top_pieces(inner))
      sub.push_back(UnitPiece{base + q.st, base + q.en, q.kind, q.body, false, std::string(), std::string()});
    std::string wo = sl(t, 0, open + 1);
    std::string wc = sl(t, close, (long)t.size());
    for (const auto &inn : flatten_linkage(text, sub)) {
      UnitPiece np = inn;
      std::string iw0 = inn.has_wrap ? inn.wo : std::string();
      std::string iw1 = inn.has_wrap ? inn.wc : std::string();
      np.has_wrap = true;
      // An anonymous namespace becomes an inline one: its kernels have external linkage in the device unit (the front end
      // drops an internal function that nothing calls), and its names are used unqualified as before.
      std::string opener = wo;
      const long nsp = str_index(wo, "namespace", 0);
      if (nsp >= 0 && strip(sl(wo, nsp + 9, open)).empty())
        opener = sl(wo, 0, nsp) + "inline namespace __nfcxx_anonymous" + sl(wo, nsp + 9, (long)wo.size());
      np.wo = opener + iw0;
      np.wc = iw1 + wc;
      out.push_back(np);
    }
  }
  return out;
}

// ---- embedded tables (defined with the device prelude below; see PORTING.md) ---------------------------------------
extern const char *const DEVICE_PRELUDE;
extern const char *const COOP_DEF;
// grid_group::sync: a sense-reversing grid barrier on two zero-initialized device words (the emitter places them in
// device memory). Each block's thread 0 arrives; the last arrival releases the generation and the others spin on it.
// The launch is cooperative (cudaLaunchCooperativeKernel), so every block is resident and the spin cannot deadlock.
static const char *const GRID_DEF =
    "__device__ unsigned __nfcxx_grid_arrived;\n"
    "__device__ unsigned __nfcxx_grid_gen;\n"
    "namespace cooperative_groups {\n"
    "struct grid_group {\n"
    "  unsigned long long thread_rank(void) const {\n"
    "    unsigned long long b = ((unsigned long long)blockIdx.z * gridDim.y + blockIdx.y) * gridDim.x + blockIdx.x;\n"
    "    return b * (blockDim.x * blockDim.y * blockDim.z) + (threadIdx.z * blockDim.y + threadIdx.y) * blockDim.x + threadIdx.x;\n"
    "  }\n"
    "  unsigned long long size(void) const {\n"
    "    return (unsigned long long)(gridDim.x * blockDim.x) * (gridDim.y * blockDim.y) * (gridDim.z * blockDim.z);\n"
    "  }\n"
    "  void sync(void) const {\n"
    "    __nfcxx_syncthreads();\n"
    "    if (threadIdx.x == 0 && threadIdx.y == 0 && threadIdx.z == 0) {\n"
    "      unsigned n = gridDim.x * gridDim.y * gridDim.z;\n"
    "      unsigned gen = atomicAdd(&__nfcxx_grid_gen, 0u);\n"
    "      __threadfence_system();\n"
    "      if (atomicAdd(&__nfcxx_grid_arrived, 1u) == n - 1u) {\n"
    "        atomicAdd(&__nfcxx_grid_arrived, 0u - n);\n"
    "        __threadfence_system();\n"
    "        atomicAdd(&__nfcxx_grid_gen, 1u);\n"
    "      } else {\n"
    "        while (atomicAdd(&__nfcxx_grid_gen, 0u) == gen) {}\n"
    "      }\n"
    "      __threadfence_system();\n"
    "    }\n"
    "    __nfcxx_syncthreads();\n"
    "  }\n"
    "};\n"
    "inline grid_group this_grid(void) { return grid_group(); }\n"
    "}\n";
extern const char *const CUB_DEF;
std::string device_decls();
std::string rewrite_builtins(const std::string &t);
std::string rewrite_is_same_v(const std::string &s);
const std::vector<std::pair<std::string, std::string>> &vector_defs_table();   // Ruby VECTOR_DEFS (ordered)
const std::vector<std::pair<std::string, std::string>> &builtin_defs_table();  // Ruby BUILTIN_DEFS (ordered)
bool lookup_def(const std::vector<std::pair<std::string, std::string>> &tbl, const std::string &key, std::string &out);

// A piece of the device unit (Ruby: the info hash of device_tu).
struct DevPiece {
  UnitPiece u;
  std::string text;
  std::string kind;  // "pp" or "code"
  bool body = false;
  std::vector<std::string> toks;
  std::vector<std::string> defined;
  bool keep = false, device = false, macro = false;
  bool var = false;  // a mutable device variable (device_var_decl)
  bool fn = false;  // a device function or tagged type: kept when a name it defines is needed (see device_tu)
};

// Ruby drop_host_members: a __host__ member definition (no __device__ or __global__) is removed with its body, keeping its
// newlines. A __host__ that does not start a member (after ; { } : or the start of the text) is left alone.
std::string drop_host_members(const std::string &t) {
  std::string out;
  long i = 0;
  long n = (long)t.size();
  const std::string w = "__host__";
  while (i < n) {
    long e = skip_literal(t, i);
    if (e >= 0) {
      out += sl(t, i, e);
      i = e;
      continue;
    }
    if (word_at(t, i, w)) {
      // Ruby out.rstrip[-1]: the last non-whitespace character of out (nil if none)
      int prev = -1;
      for (long q = (long)out.size() - 1; q >= 0; q--) {
        char c = out[(size_t)q];
        if (!(c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f' || c == '\0')) {
          prev = (unsigned char)c;
          break;
        }
      }
      long open = str_index(t, "{", i);
      long semi = str_index(t, ";", i);
      bool has_header = open >= 0 && (semi < 0 || open < semi);
      std::string header = has_header ? sl(t, i, open) : std::string();
      long close = -1;
      bool prev_ok = prev < 0 || std::string(";{}:").find((char)prev) != std::string::npos;
      if (has_header && header.find('(') != std::string::npos && header.find("__device__") == std::string::npos &&
          header.find("__global__") == std::string::npos && prev_ok)
        close = matching_brace(t, open);
      if (close >= 0) {
        long nls = 0;
        for (long q = i; q <= close; q++)
          if (ch(t, q) == '\n') nls += 1;
        out += std::string((size_t)nls, '\n');
        i = close + 1;
        continue;
      }
    }
    out.push_back(t[(size_t)i]);
    i += 1;
  }
  return out;
}

// The index of the declaration keyword after a leading `template <...>` header: the first `using` of a template
// alias (`template <typename T> using name = ...;`). The tokens do not carry the angle brackets, so the header ends
// where the first `using` starts. 0 when the piece has no template header; -1 when no `using` follows it.
static long alias_head_index(const std::vector<std::string> &toks) {
  if (toks.empty() || toks.front() != "template") return 0;
  for (size_t i = 1; i < toks.size(); i++)
    if (toks[i] == "using") return (long)i;
  return -1;
}

// The names of the #define lines inside a piece's text. A piece is a declaration or a definition, but a #define can sit in
// the middle of one (llama.cpp's common.cuh WARP_SIZE follows a table of ggml-common.h): the piece defines that name too,
// so the piece is kept when the name is needed. Comments are blanked first, as the host declarations are.
static std::vector<std::string> embedded_macros(const std::string &text) {
  std::vector<std::string> out;
  const std::string t = blank_comments(text);
  auto sp = [](char c) { return c == ' ' || c == '\t'; };
  size_t pos = 0;
  while (pos <= t.size()) {
    size_t eol = t.find('\n', pos);
    if (eol == std::string::npos) eol = t.size();
    size_t i = pos;
    while (i < eol && sp(t[i])) i++;
    if (i < eol && t[i] == '#') {
      i++;
      while (i < eol && sp(t[i])) i++;
      if (eol - i > 6 && t.compare(i, 6, "define") == 0 && sp(t[i + 6])) {
        i += 6;
        while (i < eol && sp(t[i])) i++;
        size_t b = i;
        while (i < eol && ident_c((unsigned char)t[i])) i++;
        if (i > b && !isdigit((unsigned char)t[b])) out.push_back(t.substr(b, i - b));
      }
    }
    if (eol >= t.size()) break;
    pos = eol + 1;
  }
  return out;
}

// Ruby device_tu (line 2642): the device translation unit of a unit: [text, kernel names].
// True when the word `w` ends at index `end` of s (and starts at a word boundary).
bool word_ends_at(const std::string &s, long end, const std::string &w) {
  long start = end - (long)w.size() + 1;
  if (start < 0 || s.compare((size_t)start, w.size(), w) != 0) return false;
  return start == 0 || !ident_c((unsigned char)s[start - 1]);
}

// The `if constexpr` branches between the template body's open brace and pos, outermost first. The braced else of an
// `if constexpr` block is the negated condition. A runtime if takes no instance out of the program, so it is not listed.
// An `else if constexpr` chain is refused by name: its conditions are not all read here.
std::vector<CxBranch> enclosing_constexpr_branches(const std::string &code, long body_open, long pos) {
  struct Frame {
    bool cx;
    CxBranch br;
  };
  std::vector<Frame> stack;
  bool have_last = false;
  Frame last{false, CxBranch{"", false}};
  long last_close = -1;
  for (long i = body_open + 1; i < pos && i < (long)code.size(); i++) {
    long e = skip_literal(code, i);
    if (e >= 0) { i = e - 1; continue; }
    if (code[i] == '{') {
      long p = i - 1;
      while (p > body_open && isspace((unsigned char)code[p])) p--;
      Frame f{false, CxBranch{"", false}};
      if (p > body_open && code[p] == ')') {
        long d = 0, q = p;
        for (; q > body_open; q--) {
          if (code[q] == ')') d++;
          else if (code[q] == '(') { d--; if (d == 0) break; }
        }
        long r = q - 1;
        while (r > body_open && isspace((unsigned char)code[r])) r--;
        long s = r;
        while (s > body_open && ident_c((unsigned char)code[s - 1])) s--;
        // `if constexpr (cond) {`: the word before the parenthesis is `constexpr`, and the word before that is `if`.
        if (code.substr(s, r - s + 1) == "constexpr") {
          long c = s - 1;
          while (c > body_open && isspace((unsigned char)code[c])) c--;
          long cs = c;
          while (cs > body_open && ident_c((unsigned char)code[cs - 1])) cs--;
          if (code.substr(cs, c - cs + 1) == "if") {
            long before = cs - 1;
            while (before > body_open && isspace((unsigned char)code[before])) before--;
            if (word_ends_at(code, before, "else"))
              refuse("else if constexpr at line " + std::to_string(line_of(code, i)) +
                     ": the chain of its conditions is not evaluated");
            f.cx = true;
            f.br = CxBranch{code.substr(q + 1, p - q - 1), false};
          }
        }
      } else if (p > body_open && word_ends_at(code, p, "else") && have_last && last.cx) {
        // the braced else of an `if constexpr` block: only whitespace between its closing brace and the `else`
        long w = p - 3 - 1;
        while (w > body_open && isspace((unsigned char)code[w])) w--;
        if (w == last_close) f = Frame{true, CxBranch{last.br.cond, true}};
      }
      stack.push_back(f);
    } else if (code[i] == '}') {
      if (!stack.empty()) {
        have_last = true;
        last = stack.back();
        last_close = i;
        stack.pop_back();
      }
    }
  }
  std::vector<CxBranch> out;
  for (const Frame &f : stack)
    if (f.cx) out.push_back(f.br);
  return out;
}

// Evaluates a constexpr condition for one instance. Names: the instance's template parameters, block-local integer or
// bool constants (local_constant_visible), and calls of a constexpr function of the unit whose body is one `return`.
// Operators: decimal literals, true and false, + - * / %, == != < <= > >=, ! && || (unary + and -), and parentheses.
// Anything else fails with a reason: the caller refuses by name.
struct CxCtx {
  const std::string &text;
  long pos;
  std::map<std::string, long> vars;
  std::string why;
  int depth;
};

bool cx_eval(CxCtx &cx, const std::string &expr, long &value);
bool cx_call_block(CxCtx &cx, const std::string &name, const std::vector<long> &args, long &value);

// An enumerator name (GGML_TYPE_Q4_0, MMVQ_PARAMETERS_GB10) is a symbol: the evaluator compares symbols by identity.
// A name that is a macro or a file constant has a value of its own and is not one.
static long cx_symbol(const std::string &name) {
  static std::map<std::string, long> symbols;
  auto it = symbols.find(name);
  if (it != symbols.end()) return it->second;
  long v = 1000000000L + (long)symbols.size();
  symbols[name] = v;
  return v;
}

static bool cx_enumerator_name(const CxCtx &cx, const std::string &name) {
  if (name.empty() || !(name[0] >= 'A' && name[0] <= 'Z')) return false;
  for (char c : name)
    if (!(isupper((unsigned char)c) || isdigit((unsigned char)c) || c == '_')) return false;
  std::string out;
  return !defined_macro(cx.text, name) && !file_constant_value(cx.text, name, out);
}

// The body of the single-return constexpr definition of `name` in the unit: its parameter names and return expression.
// False when there is none, or when two definitions with a body exist (an overload set is not read here).
bool find_cx_function(const std::string &text, const std::string &name, std::vector<std::string> &params,
                      std::string &body) {
  bool found = false;
  for (long i = 0; i < (long)text.size();) {
    long e = skip_literal(text, i);
    if (e >= 0) { i = e; continue; }
    if (!(ident_c((unsigned char)text[i]) && !(i > 0 && ident_c((unsigned char)text[i - 1])))) { i++; continue; }
    long j = i;
    while (j < (long)text.size() && ident_c((unsigned char)text[j])) j++;
    if (text.compare((size_t)i, (size_t)(j - i), name) != 0) { i = j; continue; }
    long k = j;
    while (k < (long)text.size() && isspace((unsigned char)text[k])) k++;
    if (k >= (long)text.size() || text[k] != '(') { i = j; continue; }
    long d = 0, close = k;
    for (; close < (long)text.size(); close++) {
      if (text[close] == '(') d++;
      else if (text[close] == ')') { d--; if (d == 0) break; }
    }
    if (close >= (long)text.size()) return false;
    long b = close + 1;
    while (b < (long)text.size() && isspace((unsigned char)text[b])) b++;
    if (b >= (long)text.size() || text[b] != '{') { i = close + 1; continue; }
    long eb = matching_brace(text, b);
    if (eb < 0) return false;
    std::string inner = strip(text.substr(b + 1, eb - b - 1));
    if (inner.compare(0, 6, "return") != 0 || inner.size() < 8 || ident_c((unsigned char)inner[6])) return false;
    std::string ret = strip(inner.substr(6));
    if (ret.empty() || ret.back() != ';') return false;
    ret.pop_back();
    if (ret.find(';') != std::string::npos || ret.find('{') != std::string::npos) return false;
    if (found) return false;
    found = true;
    params.clear();
    std::string list = text.substr(k + 1, close - k - 1);
    if (!strip(list).empty() && strip(list) != "void") {
      long start = 0;
      for (long c = 0; c <= (long)list.size(); c++) {
        if (c < (long)list.size() && list[c] != ',') continue;
        std::string part = strip(list.substr(start, c - start));
        long pe = (long)part.size();
        long ps = pe;
        while (ps > 0 && ident_c((unsigned char)part[ps - 1])) ps--;
        if (ps == pe) return false;
        params.push_back(part.substr(ps, pe - ps));
        start = c + 1;
      }
    }
    body = ret;
    i = eb + 1;
  }
  return found;
}

bool cx_tokenize(const std::string &s, std::vector<std::string> &toks, std::string &why) {
  static const char *two[] = {"==", "!=", "<=", ">=", "&&", "||"};
  for (size_t i = 0; i < s.size();) {
    unsigned char c = (unsigned char)s[i];
    if (isspace(c)) { i++; continue; }
    if (isdigit(c)) {
      size_t j = i;
      while (j < s.size() && isdigit((unsigned char)s[j])) j++;
      if (j < s.size() && ident_c((unsigned char)s[j])) { why = "literal with a suffix"; return false; }
      toks.push_back(s.substr(i, j - i));
      i = j;
      continue;
    }
    if (ident_c(c)) {
      size_t j = i;
      while (j < s.size() && ident_c((unsigned char)s[j])) j++;
      toks.push_back(s.substr(i, j - i));
      i = j;
      continue;
    }
    bool done = false;
    for (const char *op : two)
      if (s.compare(i, 2, op) == 0) { toks.push_back(op); i += 2; done = true; break; }
    if (done) continue;
    if (std::string("()+-*/%<>!,?:").find((char)c) != std::string::npos) { toks.push_back(std::string(1, (char)c)); i++; continue; }
    why = std::string("operator ") + (char)c;
    return false;
  }
  return true;
}

// Recursive descent over the tokens of one expression, with the precedence of C for the operators above.
struct CxParser {
  CxCtx &cx;
  std::vector<std::string> t;
  size_t p = 0;

  bool fail(const std::string &w) {
    if (cx.why.empty()) cx.why = w;
    return false;
  }
  bool peek(const char *s) const { return p < t.size() && t[p] == s; }

  bool all(long &v) {
    if (!cond_(v)) return false;
    if (p != t.size()) return fail("trailing tokens in the expression");
    return true;
  }
  // `c ? a : b`, the lowest precedence: both branches are read, the condition picks one.
  bool cond_(long &v) {
    if (!or_(v)) return false;
    if (!peek("?")) return true;
    p++;
    long a, b;
    if (!cond_(a)) return false;
    if (!peek(":")) return fail("missing : in a conditional");
    p++;
    if (!cond_(b)) return false;
    v = v ? a : b;
    return true;
  }
  bool or_(long &v) {
    if (!and_(v)) return false;
    while (peek("||")) { p++; long r; if (!and_(r)) return false; v = (v || r) ? 1 : 0; }
    return true;
  }
  bool and_(long &v) {
    if (!eq(v)) return false;
    while (peek("&&")) { p++; long r; if (!eq(r)) return false; v = (v && r) ? 1 : 0; }
    return true;
  }
  bool eq(long &v) {
    if (!rel(v)) return false;
    while (peek("==") || peek("!=")) {
      bool is_eq = peek("=="); p++;
      long r; if (!rel(r)) return false;
      v = (is_eq ? (v == r) : (v != r)) ? 1 : 0;
    }
    return true;
  }
  bool rel(long &v) {
    if (!add(v)) return false;
    while (peek("<") || peek("<=") || peek(">") || peek(">=")) {
      std::string op = t[p]; p++;
      long r; if (!add(r)) return false;
      bool b = op == "<" ? v < r : op == "<=" ? v <= r : op == ">" ? v > r : v >= r;
      v = b ? 1 : 0;
    }
    return true;
  }
  bool add(long &v) {
    if (!mul(v)) return false;
    while (peek("+") || peek("-")) {
      bool plus = peek("+"); p++;
      long r; if (!mul(r)) return false;
      v = plus ? v + r : v - r;
    }
    return true;
  }
  bool mul(long &v) {
    if (!unary(v)) return false;
    while (peek("*") || peek("/") || peek("%")) {
      std::string op = t[p]; p++;
      long r; if (!unary(r)) return false;
      if (op != "*" && r == 0) return fail("division by zero in the expression");
      v = op == "*" ? v * r : op == "/" ? v / r : v % r;
    }
    return true;
  }
  bool unary(long &v) {
    if (peek("!")) { p++; if (!unary(v)) return false; v = v ? 0 : 1; return true; }
    if (peek("-")) { p++; if (!unary(v)) return false; v = -v; return true; }
    if (peek("+")) { p++; return unary(v); }
    return primary(v);
  }
  bool primary(long &v) {
    if (peek("(")) {
      p++;
      if (!cond_(v)) return false;
      if (!peek(")")) return fail("missing ) in the expression");
      p++;
      return true;
    }
    if (p >= t.size()) return fail("the expression ends early");
    std::string tok = t[p];
    if (isdigit((unsigned char)tok[0])) {
      if (tok.size() > 18) return fail("a literal too large for the evaluator");
      v = std::stol(tok);
      p++;
      return true;
    }
    if (tok == "true" || tok == "false") { v = tok == "true" ? 1 : 0; p++; return true; }
    if (!ident_c((unsigned char)tok[0])) return fail("unexpected token " + tok);
    p++;
    if (peek("(")) {
      p++;
      std::vector<long> args;
      if (!peek(")")) {
        for (;;) {
          long a;
          if (!cond_(a)) return false;
          args.push_back(a);
          if (peek(",")) { p++; continue; }
          break;
        }
      }
      if (!peek(")")) return fail("missing ) in a call of " + tok);
      p++;
      std::vector<std::string> params;
      std::string body;
      if (!find_cx_function(cx.text, tok, params, body)) {
        // A body with statements (if, switch, local constants) is run by the statement evaluator below.
        if (!cx_call_block(cx, tok, args, v)) return false;
        return true;
      }
      if (params.size() != args.size()) return fail("call of " + tok + " with the wrong number of arguments");
      if (cx.depth >= 8) return fail("constexpr calls nest deeper than 8");
      CxCtx sub{cx.text, cx.pos, {}, "", cx.depth + 1};
      for (size_t k = 0; k < params.size(); k++) sub.vars[params[k]] = args[k];
      if (!cx_eval(sub, body, v)) { if (cx.why.empty()) cx.why = sub.why; return false; }
      return true;
    }
    auto it = cx.vars.find(tok);
    if (it != cx.vars.end()) { v = it->second; return true; }
    std::string val;
    if (local_constant_visible(cx.text, cx.pos, tok, val)) {
      CxCtx sub{cx.text, cx.pos, cx.vars, "", cx.depth + 1};
      if (cx.depth >= 8) return fail("constexpr constants nest deeper than 8");
      if (!cx_eval(sub, val, v)) { if (cx.why.empty()) cx.why = sub.why; return false; }
      return true;
    }
    if (cx_enumerator_name(cx, tok)) { v = cx_symbol(tok); return true; }
    return fail("name " + tok + " is not a template parameter, a block-local constant or a constexpr function");
  }
};

bool cx_eval(CxCtx &cx, const std::string &expr, long &value) {
  std::vector<std::string> toks;
  std::string why;
  if (!cx_tokenize(expr, toks, why)) { cx.why = why; return false; }
  CxParser ps{cx, toks, 0};
  return ps.all(value);
}

// The block-bodied constexpr definition of name in the unit: its parameter names, their default texts (empty when there is
// none) and the text between the braces. False when there is none, or when two definitions exist.
static bool find_cx_block(const std::string &text, const std::string &name, std::vector<std::string> &params,
                          std::vector<std::string> &defaults, std::string &body) {
  bool found = false;
  for (long i = 0; i < (long)text.size();) {
    long e = skip_literal(text, i);
    if (e >= 0) { i = e; continue; }
    if (!(ident_c((unsigned char)text[i]) && !(i > 0 && ident_c((unsigned char)text[i - 1])))) { i++; continue; }
    long j = i;
    while (j < (long)text.size() && ident_c((unsigned char)text[j])) j++;
    if (text.compare((size_t)i, (size_t)(j - i), name) != 0) { i = j; continue; }
    long k = j;
    while (k < (long)text.size() && isspace((unsigned char)text[k])) k++;
    if (k >= (long)text.size() || text[k] != '(') { i = j; continue; }
    long d = 0, close = k;
    for (; close < (long)text.size(); close++) {
      if (text[close] == '(') d++;
      else if (text[close] == ')') { d--; if (d == 0) break; }
    }
    if (close >= (long)text.size()) return false;
    long b = close + 1;
    while (b < (long)text.size() && isspace((unsigned char)text[b])) b++;
    if (b >= (long)text.size() || text[b] != '{') { i = close + 1; continue; }
    long eb = matching_brace(text, b);
    if (eb < 0) return false;
    if (found) return false;
    found = true;
    params.clear();
    defaults.clear();
    std::string list = strip(text.substr(k + 1, close - k - 1));
    if (!list.empty() && list != "void") {
      // Parameters split at the commas outside parentheses (a default may call a function).
      std::vector<std::string> parts;
      long depth = 0, start = 0;
      for (long c = 0; c <= (long)list.size(); c++) {
        if (c < (long)list.size()) {
          if (list[c] == '(') depth++;
          else if (list[c] == ')') depth--;
          if (list[c] != ',' || depth != 0) continue;
        }
        parts.push_back(list.substr(start, c - start));
        start = c + 1;
      }
      for (const std::string &raw : parts) {
        std::string part = strip(raw);
        size_t eq = part.find('=');
        std::string left = eq == std::string::npos ? part : strip(part.substr(0, eq));
        long pe = (long)left.size();
        long ps = pe;
        while (ps > 0 && ident_c((unsigned char)left[ps - 1])) ps--;
        if (ps == pe) return false;
        params.push_back(left.substr(ps, pe - ps));
        defaults.push_back(eq == std::string::npos ? "" : strip(part.substr(eq + 1)));
      }
    }
    body = text.substr(b + 1, eb - b - 1);
    i = eb + 1;
  }
  return found;
}

// A constexpr body's tokens: identifiers and numbers, the two-character operators and single punctuation. Comments are dropped.
static bool cx_block_tokens(const std::string &raw, std::vector<std::string> &toks, std::string &why) {
  std::string s;
  for (size_t i = 0; i < raw.size();) {
    if (raw.compare(i, 2, "//") == 0) { while (i < raw.size() && raw[i] != '\n') i++; continue; }
    if (raw.compare(i, 2, "/*") == 0) {
      size_t e = raw.find("*/", i + 2);
      if (e == std::string::npos) { why = "an unterminated comment"; return false; }
      i = e + 2;
      continue;
    }
    s.push_back(raw[i++]);
  }
  static const char *two[] = {"==", "!=", "<=", ">=", "&&", "||"};
  for (size_t i = 0; i < s.size();) {
    unsigned char c = (unsigned char)s[i];
    if (isspace(c)) { i++; continue; }
    if (ident_c(c)) {
      size_t j = i;
      while (j < s.size() && ident_c((unsigned char)s[j])) j++;
      toks.push_back(s.substr(i, j - i));
      i = j;
      continue;
    }
    bool done = false;
    for (const char *op : two)
      if (s.compare(i, 2, op) == 0) { toks.push_back(op); i += 2; done = true; break; }
    if (done) continue;
    if (std::string("(){};=:,+-*/%<>!?").find((char)c) != std::string::npos) { toks.push_back(std::string(1, (char)c)); i++; continue; }
    why = std::string("token ") + (char)c;
    return false;
  }
  return true;
}

// The state of one run of a constexpr body: its tokens, the read position, and what the last return or break did.
struct CxStmt {
  const std::vector<std::string> &t;
  size_t p;
  bool returned;
  bool broke;
  long ret;
  CxCtx *cx;
};

static bool cx_fail(CxStmt &st, const std::string &w) {
  if (st.cx->why.empty()) st.cx->why = w;
  return false;
}

// The expression from p to the first `stops` character outside parentheses (not consumed), its tokens joined by spaces.
static std::string cx_expr_until(const std::vector<std::string> &t, size_t &p, const std::string &stops) {
  std::string out;
  long depth = 0;
  while (p < t.size()) {
    const std::string &k = t[p];
    if (depth == 0 && k.size() == 1 && stops.find(k[0]) != std::string::npos) break;
    if (k == "(") depth++;
    else if (k == ")") depth--;
    out += (out.empty() ? "" : " ") + k;
    p++;
  }
  return out;
}

static bool cx_value(CxStmt &st, const std::string &expr, long &v) {
  CxCtx sub{st.cx->text, st.cx->pos, st.cx->vars, "", st.cx->depth + 1};
  if (!cx_eval(sub, expr, v)) {
    if (st.cx->why.empty()) st.cx->why = sub.why;
    return false;
  }
  return true;
}

// Runs the statement at st.p. A statement that is not live (an untaken branch, or after a return or break) is read, not run.
static bool cx_exec(CxStmt &st, bool live) {
  const auto &t = st.t;
  if (st.p >= t.size()) return cx_fail(st, "a constexpr body ends early");
  const std::string k = t[st.p];
  if (k == "{") {
    st.p++;
    while (st.p < t.size() && t[st.p] != "}")
      if (!cx_exec(st, live && !st.returned && !st.broke)) return false;
    if (st.p >= t.size()) return cx_fail(st, "a constexpr block is not closed");
    st.p++;
    return true;
  }
  if (k == "if") {
    st.p++;
    if (st.p >= t.size() || t[st.p] != "(") return cx_fail(st, "if without (");
    st.p++;
    std::string c = cx_expr_until(t, st.p, ")");
    if (st.p >= t.size()) return cx_fail(st, "if without )");
    st.p++;
    long v = 0;
    if (live && !cx_value(st, c, v)) return false;
    bool take = live && v != 0;
    if (!cx_exec(st, live && take)) return false;
    if (st.p < t.size() && t[st.p] == "else") {
      st.p++;
      return cx_exec(st, live && !take);
    }
    return true;
  }
  if (k == "switch") {
    st.p++;
    if (st.p >= t.size() || t[st.p] != "(") return cx_fail(st, "switch without (");
    st.p++;
    std::string s = cx_expr_until(t, st.p, ")");
    if (st.p >= t.size()) return cx_fail(st, "switch without )");
    st.p++;
    long scrut = 0;
    if (live && !cx_value(st, s, scrut)) return false;
    if (st.p >= t.size() || t[st.p] != "{") return cx_fail(st, "switch without {");
    // The matching brace: a depth count over the tokens from the open brace.
    size_t close = st.p;
    long d = 0;
    for (; close < t.size(); close++) {
      if (t[close] == "{") d++;
      else if (t[close] == "}") { d--; if (d == 0) break; }
    }
    if (close >= t.size()) return cx_fail(st, "switch body is not closed");
    // The label that matches, or default, at this switch's own level (labels in nested braces belong to nested switches).
    size_t chosen = std::string::npos, dflt = std::string::npos;
    d = 0;
    for (size_t q = st.p + 1; q < close; q++) {
      if (t[q] == "{" || t[q] == "(") d++;
      else if (t[q] == "}" || t[q] == ")") d--;
      else if (d == 0 && t[q] == "case" && live) {
        size_t lp = q + 1;
        std::string lab = cx_expr_until(t, lp, ":");
        long lv = 0;
        if (!cx_value(st, lab, lv)) return false;
        if (lv == scrut && chosen == std::string::npos) chosen = q;
      } else if (d == 0 && t[q] == "default") {
        dflt = q;
      }
    }
    size_t start = chosen != std::string::npos ? chosen : dflt;
    if (live && start != std::string::npos) {
      st.p = start;
      while (st.p < close) {
        if (t[st.p] == "case" || t[st.p] == "default") {
          while (st.p < close && t[st.p] != ":") st.p++;
          st.p++;
          continue;
        }
        if (!cx_exec(st, !st.returned && !st.broke)) return false;
      }
      st.broke = false;
    }
    st.p = close + 1;
    return true;
  }
  if (k == "return") {
    st.p++;
    std::string e = cx_expr_until(t, st.p, ";");
    if (st.p >= t.size()) return cx_fail(st, "return without ;");
    st.p++;
    if (live) {
      long v = 0;
      if (!cx_value(st, e, v)) return false;
      st.ret = v;
      st.returned = true;
    }
    return true;
  }
  if (k == "break") {
    if (st.p + 1 >= t.size() || t[st.p + 1] != ";") return cx_fail(st, "break without ;");
    st.p += 2;
    if (live) st.broke = true;
    return true;
  }
  // A local constant: `const int n = expr;`, `constexpr bool b = expr;`, `const auto a = expr;`.
  size_t q = st.p;
  while (q < t.size() && (t[q] == "const" || t[q] == "constexpr" || t[q] == "static")) q++;
  if (q + 2 < t.size() && (t[q] == "int" || t[q] == "bool" || t[q] == "long" || t[q] == "auto") && t[q + 2] == "=") {
    std::string name = t[q + 1];
    st.p = q + 3;
    std::string e = cx_expr_until(t, st.p, ";");
    if (st.p >= t.size()) return cx_fail(st, "a local constant without ;");
    st.p++;
    if (live) {
      long v = 0;
      if (!cx_value(st, e, v)) return false;
      st.cx->vars[name] = v;
    }
    return true;
  }
  return cx_fail(st, "statement " + k + " is not read by the constexpr evaluator");
}

// A call of a block-bodied constexpr function of the unit with args (its defaulted parameters take the defaults), run in
// a context of its own: the value of the body's return.
bool cx_call_block(CxCtx &cx, const std::string &name, const std::vector<long> &args, long &value) {
  std::vector<std::string> params, defaults;
  std::string body, why;
  if (!find_cx_block(cx.text, name, params, defaults, body))
    return (cx.why = "call of " + name + ": no constexpr function in the unit"), false;
  if (args.size() > params.size()) return (cx.why = "call of " + name + " with too many arguments"), false;
  if (cx.depth >= 8) return (cx.why = "constexpr calls nest deeper than 8"), false;
  CxCtx sub{cx.text, cx.pos, {}, "", cx.depth + 1};
  for (size_t k = 0; k < params.size(); k++) {
    long v = 0;
    if (k < args.size()) {
      v = args[k];
    } else if (defaults[k].empty()) {
      return (cx.why = "call of " + name + " without a value for " + params[k]), false;
    } else if (!cx_eval(sub, defaults[k], v)) {
      if (cx.why.empty()) cx.why = sub.why;
      return false;
    }
    sub.vars[params[k]] = v;
  }
  std::vector<std::string> toks;
  if (!cx_block_tokens("{" + body + "}", toks, why)) return (cx.why = "body of " + name + ": " + why), false;
  CxStmt st{toks, 0, false, false, 0, &sub};
  if (!cx_exec(st, true)) {
    if (cx.why.empty()) cx.why = sub.why;
    return false;
  }
  if (!st.returned) return (cx.why = name + " ends without a return"), false;
  value = st.ret;
  return true;
}

std::string constant_key(const std::string &text, long pos, const std::string &arg) {
  long v = 0;
  if (int_expr_value(text, pos, arg, v, 0)) return "#" + std::to_string(v);
  CxCtx cx{text, pos, {}, "", 0};
  if (cx_eval(cx, arg, v)) return "#" + std::to_string(v);
  return arg;
}

// For one instance of the enclosing template at pos: 1 when every enclosing constexpr branch is taken, 0 when one is not
// (the front end drops the address site, so the instance has no entry), -1 when a condition cannot be evaluated (why).
// std::is_same_v<A, B> and std::is_same<A, B>::value between two type arguments, once the enclosing template's
// parameters are substituted (`std::is_same_v<T, half>` with T = float): 1 or 0. The types compare as text, without
// their spaces.
std::string fold_is_same(const std::string &s) {
  std::string out;
  size_t i = 0;
  for (;;) {
    size_t p = s.find("is_same", i);
    if (p == std::string::npos) break;
    size_t lt = p + 7;
    if (s.compare(lt, 2, "_v") == 0) lt += 2;
    if (lt >= s.size() || s[lt] != '<') {
      out += s.substr(i, p + 7 - i);
      i = p + 7;
      continue;
    }
    long gt = matching_angle(s, (long)lt);
    if (gt < 0) break;
    size_t start = p >= 5 && p - 5 >= i && s.compare(p - 5, 5, "std::") == 0 ? p - 5 : p;
    out += s.substr(i, start - i);
    std::vector<std::string> args = split_top(s.substr(lt + 1, (size_t)gt - lt - 1));
    bool same = args.size() == 2;
    if (same) {
      std::string a, b;
      for (char c : args[0]) if (!white_c((unsigned char)c)) a.push_back(c);
      for (char c : args[1]) if (!white_c((unsigned char)c)) b.push_back(c);
      same = a == b;
    }
    out += same ? "1" : "0";
    i = (size_t)gt + 1;
    if (s.compare(i, 7, "::value") == 0) i += 7;
  }
  return out + s.substr(i);
}

int guards_taken(const std::string &text, long pos, const OuterTemplate &outer, const std::vector<std::string> &inst,
                 const std::vector<CxBranch> &guards, std::string &why) {
  if (guards.empty()) return 1;
  if (outer.has_pack) { why = "the enclosing template has a parameter pack"; return -1; }
  if (inst.size() != outer.names.size()) { why = "the instance does not give every template parameter"; return -1; }
  CxCtx cx{text, pos, {}, "", 0};
  for (size_t k = 0; k < inst.size(); k++) {
    // an instance argument is an expression over literals (8/8, 64/8, true); it has no names of its own
    CxCtx arg{text, pos, {}, "", 0};
    long v;
    // a type argument (float) has no value here: it reaches only the is_same folding, which substitutes it as text
    if (!cx_eval(arg, inst[k], v)) continue;
    cx.vars[outer.names[k]] = v;
  }
  for (const CxBranch &g : guards) {
    long v;
    cx.why.clear();
    std::string cond = g.cond.find("is_same") != std::string::npos
                           ? fold_is_same(substitute(g.cond, outer.names, inst, outer.has_pack, outer.pack))
                           : g.cond;
    if (!cx_eval(cx, cond, v)) { why = "the condition " + g.cond + " (" + cx.why + ")"; return -1; }
    if ((v != 0) == g.negated) return 0;
  }
  return 1;
}

// The template arguments of an address-taken instance at pos, for one instance of the enclosing template: a block-local
// constant in them takes its value with the instance's parameters substituted (V_is_K_view = (DKQ == 576) gives 1 for
// DKQ = 576), then the parameters are substituted. A local that is not an integer value is refused by name.
std::string instance_targs(const std::string &text, long pos, const std::string &raw, const OuterTemplate &outer,
                           const std::vector<std::string> &inst) {
  std::string out;
  long n = (long)raw.size();
  for (long i = 0; i < n;) {
    bool starts = ident_c((unsigned char)raw[i]) && !(raw[i] >= '0' && raw[i] <= '9') &&
                  !(i > 0 && ident_c((unsigned char)raw[i - 1]));
    if (!starts) { out += raw[i]; i++; continue; }
    long j = i;
    while (j < n && ident_c((unsigned char)raw[j])) j++;
    std::string v = raw.substr(i, j - i);
    std::string val;
    bool is_param = std::find(outer.names.begin(), outer.names.end(), v) != outer.names.end();
    if (!is_param && local_constant_visible(text, pos, v, val)) {
      std::string val2 = substitute(val, outer.names, inst, outer.has_pack, outer.pack);
      long nv;
      if (int_expr_value(text, pos, val2, nv, 0)) {
        out += std::to_string(nv);
      } else {
        bool single = !val2.empty();
        for (char cc : val2)
          if (!ident_c((unsigned char)cc)) single = false;
        if (!single)
          refuse("block-local constant " + v + " = " + val + " of an address-taken instance of " + outer.fname +
                 " (at line " + std::to_string(line_of(text, pos)) + ") is not an integer value");
        out += val2;
      }
    } else {
      out += v;
    }
    i = j;
  }
  return substitute(out, outer.names, inst, outer.has_pack, outer.pack);
}

// `#pragma unroll [N]` in front of a `for`, in the device unit: the pragma line becomes a call of __nfcxx_unroll(), which
// pathb-ptx-emit reads as the request to unroll that loop (Fn::unroll_loop). EDG does not know the pragma and drops it
// (3rd/edg src/preproc.c: an unrecognized pragma is ignored). A pragma in front of anything but a `for` is dropped.
// The end (one past the last character) of the statement that starts at s[from], or -1.
long statement_end(const std::string &s, long from) {
  const long n = (long)s.size();
  long i = from;
  auto space = [&]() {
    while (i < n) {
      if (white_c(ch(s, i))) i += 1;
      else if (sl_n(s, i, 2) == "//") while (i < n && ch(s, i) != '\n') i += 1;
      else if (sl_n(s, i, 2) == "/*") { i = str_index(s, "*/", i); if (i < 0) i = n; else i += 2; }
      else break;
    }
  };
  space();
  if (ch(s, i) == '#') return -1;
  if (ch(s, i) == '{') {
    long c = matching_brace(s, i);
    return c < 0 ? -1 : c + 1;
  }
  for (const char *w : {"for", "while", "if"}) {
    if (!word_at(s, i, w)) continue;
    i += (long)std::string(w).size();
    space();
    if (word_at(s, i, "constexpr")) { i += 9; space(); }
    if (ch(s, i) != '(') return -1;
    long c = matching_paren(s, i);
    if (c < 0) return -1;
    long e = statement_end(s, c + 1);
    if (e < 0 || w[0] != 'i') return e;
    i = e;
    space();
    return word_at(s, i, "else") ? statement_end(s, i + 4) : e;
  }
  if (word_at(s, i, "do")) return -1;
  long depth = 0;
  while (i < n) {
    long e = skip_literal(s, i);
    if (e >= 0) { i = e; continue; }
    const int c = ch(s, i);
    if (c == '(' || c == '[' || c == '{') depth += 1;
    if (c == ')' || c == ']' || c == '}') depth -= 1;
    if (depth < 0) return -1;
    if (depth == 0 && c == ';') return i + 1;
    i += 1;
  }
  return -1;
}

std::string unroll_markers(const std::string &text) {
  auto blank = [](const std::string &l) { return l.find_first_not_of(" \t\r") == std::string::npos; };
  auto trimmed = [](const std::string &l) {
    size_t a = l.find_first_not_of(" \t\r");
    return a == std::string::npos ? std::string() : l.substr(a);
  };
  std::vector<std::string> lines;
  for (size_t p = 0; p <= text.size();) {
    size_t e = text.find('\n', p);
    if (e == std::string::npos) e = text.size();
    lines.push_back(text.substr(p, e - p));
    p = e + 1;
  }
  for (size_t i = 0; i < lines.size(); i++) {
    std::string t = trimmed(lines[i]);
    if (t.empty() || t[0] != '#') continue;
    std::string d = trimmed(t.substr(1));
    if (d.compare(0, 6, "pragma") != 0) continue;
    std::string rest = trimmed(d.substr(6));
    if (rest.compare(0, 6, "unroll") != 0) continue;
    if (rest.size() > 6 && rest[6] != ' ' && rest[6] != '\t' && rest[6] != '\r') continue;
    size_t j = i + 1;
    while (j < lines.size() && blank(lines[j])) j++;
    bool before_for = j < lines.size() && trimmed(lines[j]).compare(0, 3, "for") == 0 &&
                      (trimmed(lines[j]).size() == 3 || !ident_c((unsigned char)trimmed(lines[j])[3]));
    // (a copy: two lines[i] in one expression are two exclusive borrows of the vector to the borrow checker)
    const std::string cur = lines[i];
    lines[i] = before_for ? cur.substr(0, cur.find('#')) + "__nfcxx_unroll();" : std::string();
    if (!before_for) continue;
    // The loop as the body of a statement without braces (`for (...)`, `else`): the marker and the loop are two
    // statements, so they get braces.
    size_t b = i;
    std::string before;
    while (b > 0 && before.empty()) before = trimmed(lines[--b]);
    const bool nested = !before.empty() && (before.back() == ')' || before == "else" || before == "do" ||
                                            (before.size() > 4 && before.compare(before.size() - 4, 4, "else") == 0 &&
                                             !ident_c((unsigned char)before[before.size() - 5])));
    if (!nested) continue;
    std::string rest_text;
    for (size_t k = j; k < lines.size(); k++) rest_text += lines[k] + "\n";
    long end = statement_end(rest_text, 0);
    if (end < 0) refuse("#pragma unroll: the end of the loop below it is not found");
    lines[i] = cur.substr(0, cur.find('#')) + "{ __nfcxx_unroll();";
    size_t k = j;
    for (; end > (long)lines[k].size(); k++) end -= (long)lines[k].size() + 1;
    lines[k].insert((size_t)end, " }");
  }
  std::string out;
  for (size_t i = 0; i < lines.size(); i++) {
    if (i) out += "\n";
    out += lines[i];
  }
  return out;
}

// Where a function's name stands in its definition: right before its parameter list. Or -1.
long function_name_position(const std::string &text, const std::string &name) {
  for (long i = 0; i < (long)text.size();) {
    long e = skip_literal(text, i);
    if (e >= 0) { i = e; continue; }
    if (word_at(text, i, name)) {
      long k = i + (long)name.size();
      while (white_c(ch(text, k))) k += 1;
      if (ch(text, k) == '(') return i;
    }
    i += 1;
  }
  return -1;
}

std::string one_line(std::string s) {
  s = blank_comments(s);
  for (char &c : s)
    if (white_c((unsigned char)c)) c = ' ';
  return s;
}

// The names of the namespaces a piece is in, as a prefix: `a::b::`. An anonymous one has no name.
std::string namespace_prefix(const UnitPiece &u) {
  std::string out;
  if (!u.has_wrap) return out;
  const std::vector<std::string> t = tokens_of(u.wo);
  for (size_t i = 0; i + 1 < t.size(); i++)
    if (t[i] == "namespace" && t[i + 1] != "namespace" && t[i + 1] != "__nfcxx_anonymous") out += t[i + 1] + "::";
  // `namespace a::b {`
  if (u.wo.find("::") != std::string::npos) {
    out.clear();
    for (long i = 0; (i = str_index(u.wo, "namespace", i)) >= 0;) {
      long b = str_index(u.wo, "{", i);
      if (b < 0) break;
      const std::string nm = strip(sl(u.wo, i + 9, b));
      if (!nm.empty() && nm != "__nfcxx_anonymous") out += nm + "::";
      i = b;
    }
  }
  return out;
}

// True when a function piece named like a builtin min, max or abs is an overload beside it: its first parameter is of a
// type that is no scalar, or a namespace holds it.
bool other_overload(const DevPiece &pc, const std::string &name) {
  static const std::set<std::string> overloaded = {"min", "max", "abs"};
  static const std::set<std::string> scalars = {"int", "unsigned", "signed", "long", "short", "char", "float", "double",
                                                "bool", "half", "__half"};
  if (!overloaded.count(name) || pc.macro || !pc.body) return false;
  if (!namespace_prefix(pc.u).empty()) return true;
  if (!pc.toks.empty() && pc.toks.front() == "template") return false;
  const long at = str_index(pc.text, name, 0);
  const long lp = at < 0 ? -1 : str_index(pc.text, "(", at);
  const long rp = lp < 0 ? -1 : matching_paren(pc.text, lp);
  if (rp < 0) return false;
  for (const auto &t : tokens_of(sl(pc.text, lp + 1, rp))) {
    if (t == "const") continue;
    return !scalars.count(t) && !(t.size() > 2 && t.compare(t.size() - 2, 2, "_t") == 0);
  }
  return false;
}

std::pair<std::string, std::vector<std::string>> device_tu(const std::string &text) {
  std::vector<DevPiece> pieces;
  for (const auto &u : flatten_linkage(text, [&]() {
         std::vector<UnitPiece> raw;
         for (const auto &pc : top_pieces(text))
           raw.push_back(UnitPiece{pc.st, pc.en, pc.kind, pc.body, false, std::string(), std::string()});
         return raw;
       }())) {
    DevPiece d;
    d.u = u;
    d.text = sl(text, u.st, u.en);
    d.kind = u.kind;
    d.body = u.body;
    d.toks = tokens_of(d.text);
    if (d.kind == "pp") {
      // Ruby: t.sub("#", "").gsub("\n", " ").strip
      std::string raw = d.text;
      size_t hp = raw.find('#');
      if (hp != std::string::npos) raw.erase(hp, 1);
      for (char &c : raw)
        if (c == '\n') c = ' ';
      std::string rest = strip(raw);
      std::string dw = first_word(rest);
      if (dw == "define") {
        std::string after = strip(rest.size() >= 6 ? rest.substr(6) : std::string());
        std::string first = first_word(after);
        long lp = str_index(first, "(", 0);
        std::string name = lp >= 0 ? first.substr(0, (size_t)lp) : first;
        d.defined = {name};
        d.toks = tokens_of(sl(after, (long)name.size(), (long)after.size()));
        d.macro = true;
      } else if (dw == "undef") {
        d.keep = true;
      } else if (dw == "if" || dw == "ifdef" || dw == "ifndef" || dw == "elif" || dw == "else" || dw == "endif") {
        d.keep = true;
      }
    } else {
      bool g = std::find(d.toks.begin(), d.toks.end(), "__global__") != d.toks.end();
      bool dv = std::find(d.toks.begin(), d.toks.end(), "__device__") != d.toks.end();
      const bool cv = std::find(d.toks.begin(), d.toks.end(), "__constant__") != d.toks.end();
      const bool mv = std::find(d.toks.begin(), d.toks.end(), "__managed__") != d.toks.end();
      d.device = g || dv || cv;
      DeviceVar var;
      if ((dv || cv || mv) && !g && device_var_decl(d.text, var)) {
        d.device = true;
        d.var = true;
        if (!var.is_extern) {
          const std::vector<std::string> ns = d.u.has_wrap ? opened_namespaces(d.u.wo) : std::vector<std::string>();
          std::string host = "::", path;
          for (const auto &x : ns) {
            path += (path.empty() ? "" : "::") + x;
            // (an unnamed one has a name in the device unit only)
            if (x != "-" && x != "__nfcxx_anonymous") host += x + "::";
          }
          for (const auto &name : var.names) g_device_vars.push_back(host + name + "\t" + path + "\t" + name);
        }
      }
    }
    pieces.push_back(d);
  }

  std::vector<std::string> kernels;
  std::vector<std::string> seeds;
  // The template launches of the source: each instance is a wrapper kernel (see template_site).
  for (const auto &tl : template_launches(text)) {
    std::string dep;
    if (!dependent_on_template(text, tl.pos, tl.targs, dep)) template_site(tl.name, tl.targs);
  }
  // the dependent launches: the wrapper of each instance of their enclosing template (see dependent_launches)
  for (auto &kv : dependent_launches(text)) {
    const DependentLaunch &dl = kv.second;
    for (const auto &inst : dl.insts) {
      std::vector<std::string> concrete;
      for (const auto &a : split_top(dl.targs))
        concrete.push_back(substitute(a, dl.outer.names, inst, dl.outer.has_pack, dl.outer.pack));
      template_site(dl.name, join(concrete, ", "));
    }
  }
  // Address-taken template kernel instances: a kernel instance named as a value (not called, not launched with <<<>>>),
  // for example selected by a ternary and handed to a helper. Each gets its wrapper (template_site), and the host table
  // maps the host instance's address to that wrapper (the addr file, read by pathb-ptx-emit --embed).
  g_addr_table.clear();
  // The wrappers of the launches above: the host copy has a stub of each, and a launch passes that stub. When the
  // instance's address is taken too, the table keeps both host addresses (the stub's and the instance's) for the one
  // device entry (softmax.cu launches soft_max_f32<true, 0, 0> and passes its address to cudaFuncSetAttribute).
  std::set<std::string> launched;
  for (const auto &site : g_sites) launched.insert(site.wrapper);
  auto add_addr = [&](const std::string &host, const std::string &w) {
    std::string ns;
    const std::string bare = sl(host, 0, str_index(host, "<", 0));
    for (const auto &pc : pieces)
      if (pc.device && pc.body && !namespace_prefix(pc.u).empty() &&
          function_name(remove_words(pc.text, DEVICE_QUALIFIERS)) == bare)
        ns = namespace_prefix(pc.u);
    g_addr_table.push_back({ns + host, w});
    if (launched.count(w)) g_addr_table.push_back({w, w});
  };
  // a directive (a #define body too) is not code: its uses are seen where the macro is expanded
  const std::map<long, long> addr_dirs = directive_ends(text);
  // the text without directives (same length): the explicit calls of a template are read from code only
  std::string code_text = text;
  for (const auto &d : addr_dirs)
    for (long k = d.first; k < d.second && k < (long)code_text.size(); k++)
      if (code_text[k] != '\n') code_text[k] = ' ';
  if (g_host_instances) {
    for (const auto &pc : pieces) {
      if (pc.toks.empty() || pc.toks.front() != "template" || !pc.device || !pc.body) continue;
      if (std::find(pc.toks.begin(), pc.toks.end(), "__global__") == pc.toks.end()) continue;
      const std::string name = function_name(remove_words(pc.text, DEVICE_QUALIFIERS));
      if (!name.empty()) g_unresolved.insert(name);
    }
  }
  for (long i = 0; !g_host_instances && i < (long)text.size();) {
    auto dit = addr_dirs.find(i);
    if (dit != addr_dirs.end()) { i = dit->second; continue; }
    long e = skip_literal(text, i);
    if (e >= 0) { i = e; continue; }
    bool starts = ident_c((unsigned char)text[i]) && !(i > 0 && ident_c((unsigned char)text[i - 1]));
    if (!starts) { i++; continue; }
    long j = i;
    while (j < (long)text.size() && ident_c((unsigned char)text[j])) j++;
    std::string name = text.substr(i, j - i);
    long lt = j;
    while (lt < (long)text.size() && (text[lt] == ' ' || text[lt] == '\t')) lt++;
    KernelTemplate kt;
    if (lt < (long)text.size() && text[lt] == '<' && kernel_template(name, kt)) {
      long gt = matching_angle(text, lt);
      if (gt < 0) refuse("address of template kernel " + name + ": unbalanced template arguments");
      long k = gt + 1;
      while (k < (long)text.size() && isspace((unsigned char)text[k])) k++;
      bool call = k < (long)text.size() && (text[k] == '(' || text.compare(k, 3, "<<<") == 0);
      if (!call) {
        std::string raw = strip(text.substr(lt + 1, gt - lt - 1));
        std::string dep;
        if (!dependent_on_template(text, i, raw, dep)) {
          // block-local constants (constexpr bool in the body) take their values, as the launch path does
          std::string targs = resolve_local_constants(text, raw, i);
          std::string w = template_site(name, targs);
          add_addr(name + "<" + targs + ">", w);
        } else {
          // depends on an enclosing template's parameter: one instance per explicit call of that template (as the
          // dependent launches do), each with its own wrapper and host address
          OuterTemplate outer;
          if (!enclosing_template(text, i, outer))
            refuse("address of template kernel " + name + "<" + raw + "> depends on the template parameter " + dep +
                   ", which is not a parameter of a top-level template function (at line " +
                   std::to_string(line_of(text, i)) + ")");
          std::vector<CxBranch> guards = enclosing_constexpr_branches(code_text, outer.open, i);
          std::vector<std::vector<std::string>> insts;
          if (outer.has_qual) insts = member_instances(outer, code_text);
          else insts = template_instances(outer.fname, code_text, {}, overload_key(outer.fname, (long)outer.names.size(), outer.parts, outer.min_parts));
          // A free template that the unit never instantiates (its instances are extern, defined by other units, as
          // fattn-tile.cuh's are for fattn.cu) takes no address here, as dependent_launches leaves its launches.
          const bool uninstantiated = insts.empty() && !outer.has_qual && plain_call_sites(code_text, outer.fname).empty();
          if (insts.empty() && !uninstantiated)
            refuse("address of template kernel " + name + "<" + raw + "> depends on the template parameter " + dep +
                   " of " + outer.fname + ": the unit has no explicit call of it with all its template arguments");
          if (uninstantiated && called_in_unit(code_text, outer)) g_unresolved.insert(name);
          for (const auto &inst : insts) {
            std::string why;
            int taken = guards_taken(text, i, outer, inst, guards, why);
            if (taken < 0)
              refuse("address of template kernel " + name + "<" + raw + "> is taken in a branch of " + outer.fname +
                     " (at line " + std::to_string(line_of(text, i)) + ") whose condition cannot be evaluated: " + why);
            if (taken == 0) continue;
            std::string cargs = instance_targs(text, i, raw, outer, inst);
            std::string w = template_site(name, cargs);
            add_addr(name + "<" + cargs + ">", w);
          }
        }
      }
      i = gt + 1;
      continue;
    }
    i = j;
  }
  // The host compile's instances of the unresolved kernel templates (--host-symbols): each gets its wrapper, and the
  // table maps the host instance's address to it, as for an address taken above.
  for (const auto &name : g_unresolved)
    for (const auto &targs : host_instances(name)) add_addr(name + "<" + targs + ">", template_site(name, targs));
  static const std::vector<std::string> dq(DEVICE_QUALIFIERS.begin(), DEVICE_QUALIFIERS.end());
  // Device functions are kept only when the unit names them (the fixed point below): a function that no kept piece
  // mentions is not in the unit. Kernels, and the other device pieces (classes, variables with an initializer), are kept
  // always. A function with no name of its own (`operator+`, `operator()`) is kept always too: its name is not a word the
  // code uses.
  auto has_tag = [](const std::vector<std::string> &v) {
    for (const char *w : {"struct", "class", "union", "enum"})
      if (std::find(v.begin(), v.end(), w) != v.end()) return true;
    return false;
  };
  for (auto &pc : pieces) {
    if (pc.kind == "pp") continue;
    if (!pc.device) continue;
    if (pc.var) {
      // (the emitters put a __constant__ one into constant memory by its section, which a merge of units keeps)
      const bool constant = std::find(pc.toks.begin(), pc.toks.end(), "__constant__") != pc.toks.end() &&
                            std::find(pc.toks.begin(), pc.toks.end(), "extern") == pc.toks.end();
      pc.text = (constant ? "\n__attribute__((section(\".nv.constant\")))" : "") + remove_words(pc.text, DEVICE_QUALIFIERS);
      pc.keep = true;
      seeds.insert(seeds.end(), pc.toks.begin(), pc.toks.end());
      continue;
    }
    if (str_index(pc.text, "__device__", 0) >= 0 && !pc.body && str_index(pc.text, "(", 0) < 0 &&
        !device_const(pc.text))
      refuse("device variable: " + sl(strip(pc.text), 0, 60));
    if (pc.body) {
      bool has_g = std::find(pc.toks.begin(), pc.toks.end(), "__global__") != pc.toks.end();
      bool kernel = has_g && (pc.toks.empty() || pc.toks.front() != "template");
      std::string name = function_name(remove_words(pc.text, DEVICE_QUALIFIERS));
      if (kernel) {
        if (name.empty()) refuse("kernel without a name: " + sl(strip(pc.text), 0, 60));
        // A kernel of a namespace, or one that shares its name with another function, gets a C name of its own in the
        // device unit, which the table gives for the host function's address.
        bool shared_name = false;
        for (const auto &q : pieces)
          if (&q != &pc && q.kind != "pp" && q.body && q.toks.size() > 1 && function_head(blank_comments(q.text)) &&
              function_name(remove_words(q.text, DEVICE_QUALIFIERS)) == name)
            shared_name = true;
        if (shared_name || (pc.u.has_wrap && pc.u.wo.find("namespace") != std::string::npos)) {
          const std::string ns = namespace_prefix(pc.u);
          std::string cname = "__nfcxx_k_" + sanitize(ns + name);
          std::string host = ns + name;
          long at = function_name_position(pc.text, name);
          if (at < 0) refuse("kernel " + name + ": its name is not found in its declaration");
          if (shared_name) {
            const long lp = str_index(pc.text, "(", at);
            host = "*static_cast<void (*)" + one_line(remove_words(sl(pc.text, lp, matching_paren(pc.text, lp) + 1),
                                                                   {"__grid_constant__"})) + ">(&" + host + ")";
            if (std::find(kernels.begin(), kernels.end(), cname) != kernels.end())
              cname += "_" + std::to_string(kernels.size());
          }
          if (std::find(kernels.begin(), kernels.end(), cname) != kernels.end())
            refuse("two kernels are named " + ns + name);
          pc.text = "extern \"C\" " + sl(pc.text, 0, at) + cname + sl(pc.text, at + (long)name.size(), (long)pc.text.size());
          g_addr_table.push_back({host, cname});
          name = cname;
        }
        kernels.push_back(name);
      }
      bool fn = !kernel && !has_tag(pc.toks) && !name.empty() && name != "operator" && str_index(pc.text, "(", 0) >= 0;
      // A class or enum with device code is kept when its tag is needed (a type is named to be used), with its members.
      // (the parameters of a template are not the tag: `template <class T> struct A` names A)
      const std::string no_params = blank_template_params(blank_comments(pc.text));
      std::string tag_kw;
      for (const auto &tk : tokens_of(no_params))
        if (tk == "struct" || tk == "class" || tk == "union" || tk == "enum") { tag_kw = tk; break; }
      if (!kernel && !fn && !tag_kw.empty() && !function_head(blank_comments(pc.text))) {
        std::string t = no_params;
        std::string tag = tag_after(t, tag_kw);
        if (tag_kw == "enum" && (tag == "class" || tag == "struct")) tag = tag_after(t, tag);
        if (!tag.empty()) {
          pc.fn = true;
          pc.defined = {tag};
          if (tag_kw == "enum")
            for (const auto &en : enum_enumerators(t)) pc.defined.push_back(en);
        }
      }
      if (fn) {
        pc.fn = true;
        pc.defined = {name};
        if (g_exports) {
          // external linkage: another unit's kernels may call it, whether or not a kernel of this one does
          bool external = true;
          for (const auto &tk : pc.toks)
            if (tk == "static" || tk == "inline" || tk == "__inline__" || tk == "__forceinline__" || tk == "__inline" ||
                tk == "constexpr" || tk == "template")
              external = false;
          if (external) {
            pc.keep = true;
            seeds.insert(seeds.end(), pc.toks.begin(), pc.toks.end());
          }
        }
      } else if (!pc.fn) {
        pc.keep = true;
      }
      // a class of the device side keeps its device members only: its host-only members go, and so do their tokens
      if (std::find(pc.toks.begin(), pc.toks.end(), "struct") != pc.toks.end() ||
          std::find(pc.toks.begin(), pc.toks.end(), "class") != pc.toks.end()) {
        std::string dropped = drop_host_members(pc.text);
        if (dropped != pc.text) {
          pc.text = dropped;
          pc.toks = tokens_of(dropped);
        }
      }
      // a kernel has external linkage (it is launched from the host): `static __global__ void k()` is not static in the
      // device unit, or the front end drops it when no device code calls it
      std::vector<std::string> words = dq;
      // __forceinline__ stays (inline_forceinline)
      words.erase(std::remove(words.begin(), words.end(), "__forceinline__"), words.end());
      if (has_g) words.push_back("static");
      pc.text = inline_forceinline(remove_words(pc.text, words));
      if (!pc.fn) seeds.insert(seeds.end(), pc.toks.begin(), pc.toks.end());
    } else if (str_index(pc.text, "(", 0) >= 0) {
      std::string name = has_tag(pc.toks) || str_index(pc.text, "=", 0) >= 0 || (!pc.toks.empty() && pc.toks.front() == "typedef")
                             ? std::string()
                             : function_name(remove_words(pc.text, DEVICE_QUALIFIERS));
      pc.text = remove_words(pc.text, DEVICE_QUALIFIERS);
      if (!name.empty() && name != "operator") {
        pc.fn = true;
        pc.defined = {name};
      } else {
        pc.keep = true;
        seeds.insert(seeds.end(), pc.toks.begin(), pc.toks.end());
      }
    } else if (device_const(pc.text)) {
      // a const table (`static __device__ __constant__ const uint8_t t[256] = {...};`): the prelude has no __constant__
      pc.text = remove_words(pc.text, {"__constant__"});
    }
  }

  auto has_tok = [](const std::vector<std::string> &v, const std::string &x) {
    return std::find(v.begin(), v.end(), x) != v.end();
  };
  // Host declarations: defined names, as far as a piece's text tells them. A __device__ variable (not a function) is
  // not a device function: its const branch below names it, so device code can use it (`__device__ const float a = 1.f;`).
  for (auto &pc : pieces) {
    if (pc.keep || (pc.device && !device_variable_piece(pc))) continue;
    if (pc.fn && !pc.body && !pc.defined.empty()) continue;  // a runtime variable (above)
    std::string t = blank_comments(pc.text);
    const auto &toks = pc.toks;
    if (pc.kind == "pp") continue;  // Ruby: both branches are `next`
    if (toks.empty()) continue;
    // A host constexpr function: a constant of the device code may call it (nvcc allows it in a constant expression).
    if (pc.body && has_tok(toks, "constexpr") && !has_tok(toks, "__host__") && function_head(t)) {
      const std::string name = function_name(pc.text);
      if (!name.empty() && name != "operator") {
        pc.defined = {name};
        pc.fn = true;
      }
      continue;
    }
    if (pc.body && str_index(t, "(", 0) >= 0 && !has_tok(toks, "struct") && !has_tok(toks, "class") &&
        !has_tok(toks, "union") && !has_tok(toks, "enum"))
      continue;
    // A tag with an attribute specifier (`struct alignas(N) name {...}`) has a `(` but is not a function.
    if (!pc.body && str_index(t, "(", 0) >= 0 && str_index(t, "=", 0) < 0 && toks.front() != "typedef" &&
        !has_tok(toks, "struct") && !has_tok(toks, "class") && !has_tok(toks, "union") && !has_tok(toks, "enum"))
      continue;
    if (toks.front() == "typedef") {
      // `typedef R (*name)(args)` names `name`, which follows the `(*`; otherwise the name is the last identifier.
      long fp = str_index(t, "(*", 0);
      pc.defined.clear();
      if (fp >= 0) {
        std::vector<std::string> tt = tokens_of(sl(t, fp + 2, (long)t.size()));
        if (!tt.empty()) pc.defined.push_back(tt.front());
      } else {
        pc.defined.push_back(toks.back());
      }
    } else if (alias_head_index(toks) >= 0 && toks[alias_head_index(toks)] == "using") {
      // `template <...> using name = T;` names `name` after the template header, as `using name = T;` does.
      long u = alias_head_index(toks);
      pc.defined.clear();
      if ((size_t)u + 1 < toks.size()) pc.defined.push_back(toks[(size_t)u + 1]);
      // `using n::name;` names `name`
      if (str_index(t, "=", 0) < 0 && str_index(t, "::", 0) >= 0 && toks[(size_t)u + 1] != "namespace")
        pc.defined = {toks.back()};
    } else {
      // (the parameters of a template are not the tag: `template <class T = int> struct A` names A)
      const std::string no_params = blank_template_params(t);
      std::string kw;
      for (const auto &tk : tokens_of(no_params))
        if (tk == "struct" || tk == "class" || tk == "union" || tk == "enum") {
          kw = tk;
          break;
        }
      if (!kw.empty() && !function_head(t)) {
        // The tag is the identifier written right after the keyword; an anonymous one names nothing.
        // `enum class E` and `enum struct E` name E: the tag follows the scoped-enum keyword.
        std::string tag = tag_after(no_params, kw);
        if (kw == "enum" && (tag == "class" || tag == "struct")) tag = tag_after(no_params, tag);
        pc.defined.clear();
        if (!tag.empty()) pc.defined.push_back(tag);
        if (kw == "enum")
          for (const auto &en : enum_enumerators(t)) pc.defined.push_back(en);
      } else if (pc.body) {
        // a constant with its initializer in braces and no `=` (`static constexpr Pt origin{0, 0};`): device code may read it
        const long lb = str_index(t, "{", 0);
        const std::string head = lb >= 0 ? sl(t, 0, lb) : std::string();
        const std::vector<std::string> ht = tokens_of(head);
        static const std::vector<std::string> not_a_value = {"namespace", "extern", "template", "operator", "typedef", "using", "return"};
        bool value = (has_tok(ht, "const") || has_tok(ht, "constexpr")) && ht.size() >= 3 && !strip(head).empty() && ident_c(strip(head).back());
        for (const char c : head)
          if (c == '(' || c == '=' || c == '&' || c == '*' || c == '[') value = false;
        for (const auto &w : not_a_value)
          if (has_tok(ht, w)) value = false;
        if (value && strip(sl(t, matching_brace(t, lb) + 1, (long)t.size())) == ";") {
          pc.defined.clear();
          pc.defined.push_back(ht.back());
        }
        continue;
      } else if ((has_tok(toks, "const") || has_tok(toks, "constexpr")) && device_constant_decl(t, has_tok(toks, "constexpr"))) {
        // a constant: device code may read it; other host variables are not reachable from device code.
        long eq = str_index(t, "=", 0), lb = str_index(t, "[", 0), sc = str_index(t, ";", 0);
        long cut = (long)t.size();
        if (eq >= 0) cut = eq;
        else if (lb >= 0) cut = lb;
        else if (sc >= 0) cut = sc;
        std::vector<std::string> tt = tokens_of(sl(t, 0, cut));
        pc.defined.clear();
        if (!tt.empty()) pc.defined.push_back(tt.back());
        // `constexpr int a = 1, b = 2;` defines b too
        const std::vector<std::string> decls = split_top(sl(t, 0, sc >= 0 ? sc : (long)t.size()));
        for (size_t k = 1; k < decls.size(); k++) {
          std::vector<std::string> dt = tokens_of(sl(decls[k], 0, (long)std::min(decls[k].find('='), decls[k].find('['))));
          if (!dt.empty()) pc.defined.push_back(dt.back());
        }
      }
    }
  }

  // The template arguments of an instance are written where the host names it: a local value (`count.value`,
  // `decltype(b)::value`) or a name of another namespace means nothing at the wrapper. The host compile's symbols give the
  // same instances with their values and full names, so the unit is built from those.
  if (g_retry_argv) {
    std::map<std::string, std::vector<std::string>> scopes;  // the namespaces that define a name
    for (const auto &pc : pieces)
      for (const auto &d : pc.defined) scopes[d].push_back(namespace_prefix(pc.u));
    for (const auto &site : g_sites) {
      std::string kernel_ns;
      for (const auto &pc : pieces)
        if (pc.device && pc.body && function_name(pc.text) == site.name) kernel_ns = namespace_prefix(pc.u);
      const std::string &a = site.targs;
      bool local = false;
      for (long i = 0; i < (long)a.size();) {
        if (!ident_c(ch(a, i))) { i += 1; continue; }
        long j = i;
        while (j < (long)a.size() && ident_c(ch(a, j))) j += 1;
        const std::string w = sl(a, i, j);
        const bool digit = ch(a, i) >= '0' && ch(a, i) <= '9';
        if (w == "decltype" || (!digit && ch(a, j) == '.')) local = true;
        const bool qualified = i > 0 && ch(a, i - 1) == ':';
        if (!digit && !qualified && scopes.count(w)) {
          bool seen = false;
          for (const auto &p : scopes[w])
            if (kernel_ns.compare(0, p.size(), p) == 0) seen = true;
          if (!seen) local = true;
        }
        i = j;
      }
      if (local) refuse("the template arguments of the launch of " + site.name + "<" + a + "> are not known at file scope");
    }
  }
  g_retry_argv = nullptr;  // the instances are known: a later refusal is of the device code itself

  // Fixed point: a host declaration is carried over when the unit refers to a name it defines.
  // The wrappers (see template_site) name their template arguments and parameters: a macro or constant among them is
  // a name the unit needs even when no kept kernel body mentions it (ggml-cuda's mmf: MMF_ROWS_PER_BLOCK_CDNA).
  // A #define inside a piece names the piece too (see embedded_macros). A host function body is never kept, so its
  // macros do not make it one.
  for (auto &pc : pieces) {
    if (pc.kind == "pp") continue;
    if (pc.body && !pc.device && str_index(pc.text, "(", 0) >= 0 && !has_tag(pc.toks)) continue;
    for (const auto &m : embedded_macros(pc.text)) pc.defined.push_back(m);
  }
  // The wrapper calls the template kernel (its name and the call's arguments), so both are needed.
  for (const auto &site : g_sites) {
    seeds.push_back(site.name);
    for (const auto &x : tokens_of(site.targs)) seeds.push_back(x);
    for (const auto &x : tokens_of(site.decl)) seeds.push_back(x);
    for (const auto &c : site.call)
      for (const auto &x : tokens_of(c)) seeds.push_back(x);
  }
  std::map<std::string, bool> needed;
  for (const auto &x : seeds) needed[x] = true;
  for (const auto &x : tokens_of(DEVICE_PRELUDE)) needed[x] = true;
  // A macro is kept with its tokens: its expansion names what the unit needs (a device function it calls, a constant).
  bool changed = true;
  while (changed) {
    changed = false;
    for (auto &pc : pieces) {
      if (pc.keep || (pc.device && !device_variable_piece(pc) && !pc.fn)) continue;
      if (pc.kind == "pp" && !pc.macro) continue;
      if (pc.defined.empty()) continue;
      bool any = false;
      for (const auto &dn : pc.defined)
        if (needed.count(dn)) any = true;
      if (!any) continue;
      pc.keep = true;
      changed = true;
      for (const auto &x : pc.toks) needed[x] = true;
    }
  }
  // Injected text (COOP_DEF, GRID_DEF) names builtins that the device unit does not scan, so they are needed here.
  if (needed["cg"] || needed["cooperative_groups"])
    for (const auto &x : tokens_of(COOP_DEF)) needed[x] = true;
  if (needed["this_grid"] || needed["grid_group"])
    for (const auto &x : tokens_of(GRID_DEF)) needed[x] = true;
  // The standard library's names that device code may use are builtins under their qualified names (`std::min`: the device
  // unit has no host headers), which the kept pieces name.
  for (const auto &pc : pieces)
    if (pc.keep)
      for (const auto &x : std_names_of(pc.text)) needed[x] = true;
  // A builtin that is emitted names the builtins its own text uses (the cooperative-groups tile uses threadIdx).
  for (bool grew = true; grew;) {
    grew = false;
    for (const auto &kv : builtin_defs_table()) {
      if (!needed[kv.first]) continue;
      for (const auto &x : tokens_of(kv.second))
        if (!needed[x]) { needed[x] = true; grew = true; }
      for (const auto &x : std_names_of(kv.second))
        if (!needed[x]) { needed[x] = true; grew = true; }
    }
  }
  // Placement new is <new>'s, which the device unit does not have: its two functions, unless the unit has its own.
  if (needed.count("new")) {
    bool own = false;
    for (const auto &pc : pieces)
      if (pc.keep && has_tok(pc.toks, "operator") && has_tok(pc.toks, "new") && pc.text.find("operator new") != std::string::npos) own = true;
    if (!own) needed["__nfcxx_placement_new"] = true;
  }
  // A `using namespace n;` is kept when the unit keeps a piece of n (ggml-cuda's mmq-vec-dot.cuh uses tile that way).
  for (auto &pc : pieces) {
    if (pc.keep || pc.kind == "pp") continue;
    if (pc.toks.size() < 2 || pc.toks[0] != "using" || pc.toks[1] != "namespace") continue;
    if (pc.toks.size() < 3) continue;
    const std::string ns = pc.toks[2];
    bool kept = false;
    for (const auto &k : pieces)
      if (k.keep && k.kind != "pp" && k.u.has_wrap && namespace_opened(k.u.wo, ns)) kept = true;
    if (kept) pc.keep = true;
  }

  // A plain (non-const) file-scope host variable that a kept device piece reads: nvcc rejects it ("identifier is undefined
  // in device code"), so the device unit refuses it by name instead of dropping the declaration and failing later. const
  // and constexpr globals are left to the constant rule above (nvcc accepts the scalar ones).
  {
    std::set<std::string> host_vars;
    for (const auto &pc : pieces) {
      if (pc.keep || pc.device || pc.fn || pc.body || pc.kind == "pp" || pc.toks.empty()) continue;
      const std::string &f = pc.toks.front();
      if (f == "typedef" || f == "using" || f == "struct" || f == "class" || f == "union" || f == "enum" ||
          f == "namespace" || f == "template" || f == "extern" || f == "static_assert")
        continue;
      if (has_tok(pc.toks, "const") || has_tok(pc.toks, "constexpr")) continue;
      std::string t = blank_comments(pc.text);
      long eq = str_index(t, "=", 0), lb = str_index(t, "[", 0), sc = str_index(t, ";", 0);
      if (eq < 0 && sc < 0) continue;
      if (eq < 0 && str_index(t, "(", 0) >= 0) continue;  // a prototype
      long cut = (long)t.size();
      if (eq >= 0) cut = eq;
      if (lb >= 0 && lb < cut) cut = lb;
      if (eq < 0 && sc >= 0 && sc < cut) cut = sc;
      std::vector<std::string> tt = tokens_of(sl(t, 0, cut));
      if (!tt.empty() && !tt.back().empty() && ident_c((unsigned char)tt.back()[0])) host_vars.insert(tt.back());
    }
    for (const auto &pc : pieces) {
      if (!pc.keep || !pc.device) continue;
      const auto &tk = pc.toks;
      for (size_t i = 0; i < tk.size(); i++) {
        if (!host_vars.count(tk[i])) continue;
        // A declaration of the name in the piece (`float table`, `float *table`) is not a use of the host variable. A word
        // that starts an expression (`return table[i]`) is not a type name.
        static const std::set<std::string> expr_words = {"return", "case", "else", "do", "throw", "co_return", "sizeof",
                                                         "new", "delete", "goto", "if", "while", "for", "switch"};
        auto type_word = [&](size_t k) {
          return !tk[k].empty() && ident_c((unsigned char)tk[k][0]) && !expr_words.count(tk[k]);
        };
        if (i >= 1 && type_word(i - 1)) continue;
        if (i >= 2 && (tk[i - 1] == "*" || tk[i - 1] == "&") && type_word(i - 2)) continue;
        refuse("host variable " + tk[i] + " read in device code: nvcc does not allow it (identifier is undefined in device code)");
      }
    }
  }

  std::string out = "// Device side of a .cu file, generated by scripts/cuda-rewrite.rb --device. Do not edit.\n";
  {
    // The prelude's __CUDA_ARCH__ follows the target too (see device_cuda_arch).
    std::string pre = DEVICE_PRELUDE;
    const std::string arch_line = "#define __CUDA_ARCH__ 750\n";
    size_t at = pre.find(arch_line);
    if (at != std::string::npos)
      pre.replace(at, arch_line.size(), "#define __CUDA_ARCH__ " + std::to_string(device_cuda_arch()) + "\n");
    out += pre;
    // The shaders and AMD's back end have no PTX conversions, whatever NFCXX_SM says
    const char *target = std::getenv("NFCXX_CUDA_TARGET");
    if (target && *target && std::string(target) != "nvidia") out += "#define __NFCXX_NO_PTX_FP8 1\n";
    // a processor decodes e4m3 itself (lib/cuda/cpu/nfcxx_kernel.h's nfc_e4m3x2_h2): halves are not its own numbers
    if (target && (std::string(target) == "cpu" || std::string(target) == "hexagon")) out += "#define __NFCXX_CPU_FP8 1\n";
    // the kernels' __launch_bounds__ (strip_launch_bounds): the arguments, and the call the emitter reads
    if (g_launch_bounds_used)
      out += "extern \"C\" void __nfcxx_launch_bounds(unsigned int, unsigned int);\n"
             "constexpr unsigned int __nfcxx_lb_threads(unsigned int n, unsigned int = 0, unsigned int = 0) { return n; }\n"
             "constexpr unsigned int __nfcxx_lb_blocks(unsigned int, unsigned int m = 0, unsigned int = 0) { return m; }\n";
  }
  out += device_decls();
  out += "\n";
  // A vector type the device code names, and the source does not define: its declaration (once per type).
  std::map<std::string, bool> done;
  // The float2 conversions below take or return float2: its declaration is needed whenever one of them is.
  if (needed["__half22float2"] || needed["__float22half2_rn"]) needed["float2"] = true;
  for (const auto &kv : vector_defs_table()) {
    const std::string &name = kv.first;
    if (!needed[name]) continue;
    bool defined_here = false;
    for (const auto &pc : pieces)
      if (pc.keep && has_tok(pc.defined, name)) defined_here = true;
    if (defined_here) continue;
    std::string base = name.compare(0, 5, "make_") == 0 ? name.substr(5) : name;
    if (done[base]) continue;
    done[base] = true;
    std::string text_base;
    lookup_def(vector_defs_table(), base, text_base);
    out += text_base + "\n";
  }
  // A range-for over a braced list (`for (int s : {a, b})`) needs std::initializer_list, and the device unit does not
  // carry <initializer_list>. Defined here (once) when a kept piece has such a loop and does not define the type itself.
  {
    bool braced_for = false, defined_il = false;
    for (const auto &pc : pieces) {
      if (!pc.keep) continue;
      if (has_tok(pc.defined, "initializer_list")) defined_il = true;
      if (!braced_for && has_braced_range_for(pc.text)) braced_for = true;
    }
    if ((braced_for || needed["std::initializer_list"]) && !defined_il) out += INIT_LIST_DEF;
  }
  if (needed["half2"] || needed["__half2"]) {
    needed["__nfcxx_half2_ops"] = true;
    for (const char *n : {"__hadd2", "__hsub2", "__hmul2", "__hdiv2"}) needed[n] = true;
  }
  if (needed["is_same_v"]) needed["is_same"] = true;  // std::is_same_v is rewritten to std::is_same (rewrite_is_same_v)
  // Shared helpers of the math wrappers: each is emitted once, whichever of its users the unit names.
  // The text of COOP_DEF and CUB_DEF uses device builtins: their definitions are needed whenever the text is inserted.
  if (needed["cg"] || needed["cooperative_groups"])
    for (const auto &x : tokens_of(COOP_DEF)) needed[x] = true;
  if (needed["cub"])
    for (const auto &x : tokens_of(CUB_DEF)) needed[x] = true;
  if (needed["sinf"] || needed["cosf"]) needed["__nfcxx_sincosf"] = true;
  if (needed["expm1f"] || needed["tanhf"]) needed["__nfcxx_expm1f"] = true;
  if (needed["log2f"]) needed["__float_as_uint"] = true;
  if (needed["atan2f"] || needed["asinf"] || needed["acosf"]) needed["__nfcxx_atan2d"] = true;
  // The tiles of cooperative groups shuffle with the idx form (COOP_DEF uses __shfl_sync).
  if (needed["cg"] || needed["cooperative_groups"]) needed["__shfl_sync"] = true;
  // Names that share a text (the bf16 block of several names) emit it once.
  std::set<std::string> emitted_defs;
  for (const auto &kv : builtin_defs_table()) {
    if (!needed[kv.first]) continue;
    // The unit's own definition replaces the builtin, unless it is another overload: a function for a class type
    // (`vec3 max(vec3, vec3)`), or one in a named namespace.
    bool defined_here = false;
    for (const auto &pc : pieces)
      if (pc.keep && has_tok(pc.defined, kv.first) && !other_overload(pc, kv.first)) defined_here = true;
    if (defined_here) continue;
    if (!emitted_defs.insert(kv.second).second) continue;
    out += kv.second;
  }
  bool coop_defined = false;
  for (const auto &pc : pieces)
    if (pc.keep && has_tok(pc.defined, "cooperative_groups")) coop_defined = true;
  if ((needed["cg"] || needed["cooperative_groups"]) && !coop_defined) out += rewrite_builtins(COOP_DEF);
  if (needed["this_grid"] || needed["grid_group"]) out += rewrite_builtins(GRID_DEF);
  if (needed["cub"]) out += rewrite_builtins(CUB_DEF);
  for (const auto &pc : pieces) {
    if (!pc.keep) continue;
    std::string code = rewrite_is_same_v(rewrite_builtins(pc.text));
    if (pc.u.has_wrap && pc.kind != "pp") out += pc.u.wo + code + pc.u.wc;
    else out += code;
    out += "\n";
  }
  for (const auto &site : g_sites) {
    std::string wo, wc;
    for (const auto &pc : pieces)
      if (pc.keep && pc.device && pc.body && pc.u.has_wrap && !namespace_prefix(pc.u).empty() &&
          function_name(pc.text) == site.name) {
        wo = pc.u.wo;
        wc = pc.u.wc;
      }
    out += wo + "extern \"C\" void " + site.wrapper + "(" + site.decl + ") { " + site.name + "<" + site.targs + ">(" +
           join(site.call, ", ") + "); }" + wc + "\n";
    kernels.push_back(site.wrapper);
  }
  // Ruby kernels.uniq (first occurrences kept)
  std::vector<std::string> uniq;
  for (const auto &k : kernels)
    if (std::find(uniq.begin(), uniq.end(), k) == uniq.end()) uniq.push_back(k);
  return {unroll_markers(out), uniq};
}

// Ruby rewrite_is_same_v (line 2824): std::is_same_v<A, B> is read through the struct form std::is_same<A, B>::value.
// std::int8_t and the other <cstdint> names are the prelude's global ones.
std::string rewrite_is_same_v(const std::string &s) {
  const std::string key = "std::is_same_v<";
  static const std::set<std::string> plain = {"int8_t", "uint8_t", "int16_t", "uint16_t", "int32_t", "uint32_t",
                                              "int64_t", "uint64_t", "size_t", "uintptr_t"};
  std::string out;
  long i = 0;
  long n = (long)s.size();
  while (i < n) {
    long e = skip_literal(s, i);
    if (e >= 0) {
      out += sl(s, i, e);
      i = e;
      continue;
    }
    if (sl_n(s, i, 5) == "std::" && !(i > 0 && (ident_c(ch(s, i - 1)) || ch(s, i - 1) == ':'))) {
      long j = i + 5;
      while (j < n && ident_c(ch(s, j))) j += 1;
      if (plain.count(sl(s, i + 5, j))) {
        i += 5;
        continue;
      }
    }
    if (sl_n(s, i, (long)key.size()) == key && !(i > 0 && ident_c(ch(s, i - 1)))) {
      long j = i + (long)key.size();
      long depth = 1;
      while (j < n && depth > 0) {
        long e2 = skip_literal(s, j);
        if (e2 >= 0) {
          j = e2;
          continue;
        }
        if (ch(s, j) == '<') depth += 1;
        if (ch(s, j) == '>') depth -= 1;
        j += 1;
      }
      out += "std::is_same<" + sl(s, i + (long)key.size(), j - 1) + ">::value";
      i = j;
      continue;
    }
    out.push_back(s[(size_t)i]);
    i += 1;
  }
  return out;
}

// The start of the logical line holding s[i] (a line continued with a backslash belongs to the line before).
static long logical_line_start(const std::string &s, long i) {
  long b = i;
  while (b > 0 && ch(s, b - 1) != '\n') b -= 1;
  while (b >= 2 && ch(s, b - 2) == '\\') {
    b -= 1;
    while (b > 0 && ch(s, b - 1) != '\n') b -= 1;
  }
  return b;
}

// The `{` that opens the body of the function whose declaration continues at s[from], or -1 when a `;` at bracket
// depth 0 ends a declaration first (a forward declaration has no body).
static long function_body_open(const std::string &s, long from) {
  long n = (long)s.size();
  long depth = 0;
  for (long i = from; i < n;) {
    long e = skip_literal(s, i);
    if (e >= 0) {
      i = e;
      continue;
    }
    int c = ch(s, i);
    if (c == '(' || c == '[') {
      depth += 1;
    } else if (c == ')' || c == ']') {
      depth -= 1;
    } else if (depth == 0 && c == '{') {
      return i;
    } else if (depth == 0 && (c == ';' || c == '}')) {
      return -1;
    }
    i += 1;
  }
  return -1;
}

// Ruby strip_launch_bounds (line 2860): __launch_bounds__(...) is removed with its argument list (newlines kept).
// In the device unit (not --hip), the bounds go to the body of the kernel they qualify instead: its first statement
// becomes `{ enum : unsigned int { __nfcxx_lb_n = __nfcxx_lb_threads(ARGS), __nfcxx_lb_m = __nfcxx_lb_blocks(ARGS) };
// __nfcxx_launch_bounds(__nfcxx_lb_n, __nfcxx_lb_m); }`. The enumerators make the front end fold ARGS (a constexpr
// call, a template parameter) in each instance, so the IR has the call with two constants; pathb-ptx-emit writes them
// as the entry's .maxntid and .minnctapersm, as nvcc does. Without .maxntid, ptxas assumes blocks of up to 1024 threads
// and caps a kernel at 64 registers (llama.cpp's flash_attn_ext_vec: its loads then come one at a time).
std::string strip_launch_bounds(const std::string &s) {
  std::string out;
  long i = 0;
  long n = (long)s.size();
  const std::string lb = "__launch_bounds__";
  long insert_at = -1;  // the body `{` that gets the bounds (device unit)
  std::string insert;
  while (i < n) {
    if (i == insert_at) {
      out += "{" + insert;
      insert_at = -1;
      i += 1;
      continue;
    }
    long e = skip_literal(s, i);
    if (e >= 0) {
      out += sl(s, i, e);
      i = e;
      continue;
    }
    if (word_at(s, i, lb)) {
      long j = i + (long)lb.size();
      while (j < n && white_c(ch(s, j))) j += 1;
      if (j < n && ch(s, j) == '(') {
        long close = matching_paren(s, j);
        if (close < 0) refuse("unterminated __launch_bounds__");
        // keep the newlines inside the argument list, so line numbers do not move
        long nls = 0;
        for (long q = i; q <= close; q++)
          if (ch(s, q) == '\n') nls += 1;
        out += std::string((size_t)nls, '\n');
        long ls = logical_line_start(s, i);
        while (ls < i && white_c(ch(s, ls))) ls += 1;
        if (g_device_mode && !g_hip_mode && insert_at < 0 && ch(s, ls) != '#') {
          long body = function_body_open(s, close + 1);
          if (body >= 0) {
            std::string args;
            for (long q = j + 1; q < close; q++) args.push_back(white_c(ch(s, q)) ? ' ' : s[(size_t)q]);
            insert_at = body;
            insert = " { enum : unsigned int { __nfcxx_lb_n = __nfcxx_lb_threads(" + args +
                     "), __nfcxx_lb_m = __nfcxx_lb_blocks(" + args +
                     ") }; __nfcxx_launch_bounds(__nfcxx_lb_n, __nfcxx_lb_m); }";
            g_launch_bounds_used = true;
          }
        }
        i = close + 1;
        continue;
      }
    }
    out.push_back(s[(size_t)i]);
    i += 1;
  }
  return out;
}

std::string replace_dynamic_uses(const std::string &s, const std::map<std::string, std::string> &names);
bool enclosing_block(const std::string &s, long pos, long &open_out, long &close_out);

// Ruby dynamic_shared_rewrite (line 2894): `extern __shared__ T name[];` is removed and its uses become typed pointers.
std::string dynamic_shared_rewrite(const std::string &s) {
  std::map<std::string, std::string> names;
  std::vector<std::string> order;  // Ruby Hash keeps insertion order (names are looked up by key only)
  std::string out;
  long i = 0;
  long n = (long)s.size();
  while (i < n) {
    long e = skip_literal(s, i);
    if (e >= 0) {
      out += sl(s, i, e);
      i = e;
      continue;
    }
    if (word_at(s, i, "extern")) {
      long j = i + 6;
      while (j < n && white_c(ch(s, j))) j += 1;
      if (word_at(s, j, "__shared__")) {
        long k = j + 10;
        long semi = str_index(s, ";", k);
        if (semi < 0) refuse("extern __shared__ declaration without ';'");
        std::string decl = strip(sl(s, k, semi));
        long m = -1;
        for (long q = (long)decl.size() - 1; q >= 0; q--)
          if (decl[(size_t)q] == '[') {
            m = q;
            break;
          }
        bool bracket_ok = m >= 0 && !decl.empty() && decl.back() == ']' && strip(sl(decl, m + 1, (long)decl.size() - 1)).empty();
        if (!bracket_ok) refuse("extern __shared__ " + decl + ": only an unsized array (T name[]) is dynamic shared memory");
        std::string head = strip(sl(decl, 0, m));
        long q = (long)head.size();
        while (q > 0 && ident_c(ch(head, q - 1))) q -= 1;
        std::string name = sl(head, q, (long)head.size());
        std::string type = strip(sl(head, 0, q));
        if (name.empty() || type.empty()) refuse("extern __shared__ " + decl + ": no type or name");
        if (names.count(name) && names[name] != type)
          refuse("extern __shared__ " + name + ": declared with types " + names[name] + " and " + type);
        names[name] = type;
        for (long q2 = i; q2 <= semi; q2++)
          if (ch(s, q2) == '\n') out += "\n";
        i = semi + 1;
        continue;
      }
    }
    out.push_back(s[(size_t)i]);
    i += 1;
  }
  if (names.empty()) return out;
  return replace_dynamic_uses(out, names);
}

// Ruby refuse_unlowered_cccl (line 2961): CUB and grid-wide cooperative groups are refused by name.
// CUB's block-level members used by ggml-cuda (cumsum.cu's BlockScan, ssm-scan.cu's BlockLoad, BlockStore and BlockScan),
// in namespace cub. The arrangement is CUB's: thread t holds items t*N .. t*N+N-1 of the block; the warp-transposed
// algorithms only change how memory is accessed, not that arrangement. Device-wide calls are refused (see the scan).
const char *const CUB_DEF = R"CUB(namespace cub {
enum BlockLoadAlgorithm { BLOCK_LOAD_DIRECT, BLOCK_LOAD_WARP_TRANSPOSE };
enum BlockStoreAlgorithm { BLOCK_STORE_DIRECT, BLOCK_STORE_WARP_TRANSPOSE };
template <typename T, int BLOCK_THREADS, int ITEMS_PER_THREAD, BlockLoadAlgorithm ALGORITHM = BLOCK_LOAD_DIRECT>
class BlockLoad {
public:
  struct TempStorage { int unused; };
  __device__ BlockLoad(TempStorage &) {}
  __device__ void Load(const T *input, T (&items)[ITEMS_PER_THREAD]) const {
    for (int n = 0; n < ITEMS_PER_THREAD; n++) items[n] = input[threadIdx.x * ITEMS_PER_THREAD + n];
  }
};
template <typename T, int BLOCK_THREADS, int ITEMS_PER_THREAD, BlockStoreAlgorithm ALGORITHM = BLOCK_STORE_DIRECT>
class BlockStore {
public:
  struct TempStorage { int unused; };
  __device__ BlockStore(TempStorage &) {}
  __device__ void Store(T *output, const T (&items)[ITEMS_PER_THREAD]) const {
    for (int n = 0; n < ITEMS_PER_THREAD; n++) output[threadIdx.x * ITEMS_PER_THREAD + n] = items[n];
  }
};
enum BlockScanAlgorithm { BLOCK_SCAN_RAKING, BLOCK_SCAN_RAKING_MEMOIZE, BLOCK_SCAN_WARP_SCANS };
enum BlockReduceAlgorithm { BLOCK_REDUCE_RAKING, BLOCK_REDUCE_WARP_REDUCTIONS };
struct Sum { template <typename T> __device__ T operator()(const T &a, const T &b) const { return a + b; } };
struct Max { template <typename T> __device__ T operator()(const T &a, const T &b) const { return a < b ? b : a; } };
struct Min { template <typename T> __device__ T operator()(const T &a, const T &b) const { return b < a ? b : a; } };
__device__ int __nfcxx_block_tid(void) { return (threadIdx.z * blockDim.y + threadIdx.y) * blockDim.x + threadIdx.x; }
// Threads in x-major order; BLOCK_THREADS (x * y * z) is a multiple of 32, as every full warp shuffles.
template <typename T, int DIM_X, BlockScanAlgorithm ALGORITHM = BLOCK_SCAN_RAKING, int DIM_Y = 1, int DIM_Z = 1>
class BlockScan {
  enum { THREADS = DIM_X * DIM_Y * DIM_Z, WARPS = THREADS / 32 };
  static_assert(THREADS % 32 == 0, "cub::BlockScan: a partial warp is not lowered");
public:
  struct TempStorage { T warp_totals[WARPS]; };
  __device__ BlockScan(TempStorage &temp) : temp_(temp) {}
  __device__ void InclusiveSum(T input, T &output) {
    T aggregate;
    InclusiveSum(input, output, aggregate);
  }
  __device__ void InclusiveSum(T input, T &output, T &block_aggregate) {
    const int tid = __nfcxx_block_tid();
    const int lane = tid & 31;
    const int warp = tid >> 5;
    T v = input;
    for (int off = 1; off < 32; off <<= 1) {
      T u = __shfl_up_sync(0xffffffffu, v, off);
      if (lane >= off) v += u;
    }
    if (lane == 31) temp_.warp_totals[warp] = v;
    __syncthreads();
    T prefix = T(0);
    for (int w = 0; w < warp; w++) prefix += temp_.warp_totals[w];
    T total = T(0);
    for (int w = 0; w < WARPS; w++) total += temp_.warp_totals[w];
    output = v + prefix;
    block_aggregate = total;
    __syncthreads();
  }
  // integers only: the sum before a thread is its inclusive sum less its own value (a float would round)
  __device__ void ExclusiveSum(T input, T &output) {
    T aggregate;
    ExclusiveSum(input, output, aggregate);
  }
  __device__ void ExclusiveSum(T input, T &output, T &block_aggregate) {
    static_assert(T(1) / T(2) == T(0), "cub::BlockScan::ExclusiveSum: only integers are lowered");
    T inclusive;
    InclusiveSum(input, inclusive, block_aggregate);
    output = inclusive - input;
  }
  // N items per thread, a thread's items in a row
  template <int N> __device__ void ExclusiveSum(T (&input)[N], T (&output)[N], T &block_aggregate) {
    T own = T(0);
    for (int k = 0; k < N; k++) own += input[k];
    T at;
    ExclusiveSum(own, at, block_aggregate);
    for (int k = 0; k < N; k++) {
      const T v = input[k];  // input and output may be one array
      output[k] = at;
      at += v;
    }
  }
  template <int N> __device__ void ExclusiveSum(T (&input)[N], T (&output)[N]) {
    T aggregate;
    ExclusiveSum(input, output, aggregate);
  }
private:
  TempStorage &temp_;
};
// CUB gives the result to thread 0 and leaves the others' undefined; here every thread gets it.
template <typename T, int DIM_X, BlockReduceAlgorithm ALGORITHM = BLOCK_REDUCE_RAKING, int DIM_Y = 1, int DIM_Z = 1>
class BlockReduce {
  enum { THREADS = DIM_X * DIM_Y * DIM_Z, WARPS = THREADS / 32 };
  static_assert(THREADS % 32 == 0, "cub::BlockReduce: a partial warp is not lowered");
public:
  struct TempStorage { T warp_totals[WARPS]; };
  __device__ BlockReduce(TempStorage &temp) : temp_(temp) {}
  template <typename Op> __device__ T Reduce(T input, Op op) {
    const int tid = __nfcxx_block_tid();
    T v = input;
    for (int off = 16; off > 0; off >>= 1) v = op(v, __shfl_xor_sync(0xffffffffu, v, off));
    if ((tid & 31) == 0) temp_.warp_totals[tid >> 5] = v;
    __syncthreads();
    T total = temp_.warp_totals[0];
    for (int w = 1; w < WARPS; w++) total = op(total, temp_.warp_totals[w]);
    __syncthreads();
    return total;
  }
  __device__ T Sum(T input) { return Reduce(input, cub::Sum()); }
private:
  TempStorage &temp_;
};
}
)CUB";

void refuse_unlowered_cccl(const std::string &s) {
  long i = 0;
  long n = (long)s.size();
  while (i < n) {
    long e = skip_literal(s, i);
    if (e >= 0) {
      i = e;
      continue;
    }
    if (word_at(s, i, "cub")) {
      long j = i + 3;
      while (j < n && white_c(ch(s, j))) j += 1;
      if (sl_n(s, j, 2) == "::") {
        // The block-level members in CUB_DEF are lowered; the device-wide ones (DeviceScan, ...) are refused by name.
        long k = j + 2;
        while (k < n && white_c(ch(s, k))) k += 1;
        long m = k;
        while (m < n && ident_c((unsigned char)s[(size_t)m])) m += 1;
        std::string member = s.substr((size_t)k, (size_t)(m - k));
        static const std::set<std::string> lowered = {"BlockScan", "BlockLoad", "BlockStore", "BLOCK_LOAD_DIRECT",
                                                      "BLOCK_LOAD_WARP_TRANSPOSE", "BLOCK_STORE_DIRECT",
                                                      "BLOCK_STORE_WARP_TRANSPOSE", "BlockReduce", "Sum", "Max", "Min",
                                                      "BLOCK_SCAN_RAKING", "BLOCK_SCAN_RAKING_MEMOIZE", "BLOCK_SCAN_WARP_SCANS",
                                                      "BLOCK_REDUCE_RAKING", "BLOCK_REDUCE_WARP_REDUCTIONS"};
        if (!lowered.count(member)) {
          long line = 1;
          for (long q = 0; q < i; q++)
            if (s[(size_t)q] == '\n') line++;
          refuse("cub::" + member + " at line " + std::to_string(line) +
                 ": device-wide CUB is not lowered (it launches its own kernels and needs temporary storage)");
        }
      }
    }
    i += 1;
  }
}

// Ruby block_index (line 3010): every brace event of a text in one pass.
struct BlockEvent {
  long pos;
  long open;  // the innermost open `{` after the brace, or -1 (nil)
};
struct BlockIndex {
  std::vector<BlockEvent> events;
  std::map<long, long> closes;  // `{` => its `}` (or the text length when unclosed)
};
IdentKey g_block_key;
BlockIndex g_block_index;

const BlockIndex &block_index(const std::string &s) {
  if (g_block_key.is(s)) return g_block_index;
  BlockIndex idx;
  std::vector<long> stack;
  long k = 0;
  long n = (long)s.size();
  while (k < n) {
    long e = skip_literal(s, k);
    if (e >= 0) {
      k = e;
      continue;
    }
    if (ch(s, k) == '{') {
      stack.push_back(k);
      idx.events.push_back(BlockEvent{k, stack.back()});
    } else if (ch(s, k) == '}' && !stack.empty()) {
      idx.closes[stack.back()] = k;
      stack.pop_back();
      idx.events.push_back(BlockEvent{k, stack.empty() ? -1 : stack.back()});
    }
    k += 1;
  }
  for (long o : stack) idx.closes[o] = n;
  g_block_index = idx;
  g_block_key.set(s);
  return g_block_index;
}

// Ruby enclosing_block_scan (line 3037): the innermost block of pos by a scan from the start (short texts).
bool enclosing_block_scan(const std::string &s, long pos, long &open_out, long &close_out) {
  std::vector<long> stack;
  long i = 0;
  while (i < pos) {
    long e = skip_literal(s, i);
    if (e >= 0) {
      i = e;
      continue;
    }
    if (ch(s, i) == '{') stack.push_back(i);
    if (ch(s, i) == '}' && !stack.empty()) stack.pop_back();
    i += 1;
  }
  if (stack.empty()) return false;
  long open = stack.back();
  long depth = 0;
  long j = open;
  long n = (long)s.size();
  while (j < n) {
    long e = skip_literal(s, j);
    if (e >= 0) {
      j = e;
      continue;
    }
    if (ch(s, j) == '{') depth += 1;
    if (ch(s, j) == '}') depth -= 1;
    if (depth == 0) {
      open_out = open;
      close_out = j;
      return true;
    }
    j += 1;
  }
  open_out = open;
  close_out = n;
  return true;
}

// Ruby enclosing_block (line 2988): the innermost `{ ... }` block containing pos, as [open, close]; false at file scope.
bool enclosing_block(const std::string &s, long pos, long &open_out, long &close_out) {
  if ((long)s.size() < 4000) return enclosing_block_scan(s, pos, open_out, close_out);
  const BlockIndex &idx = block_index(s);
  const auto &events = idx.events;
  size_t lo = 0, hi = events.size();
  while (lo < hi) {
    size_t mid = (lo + hi) / 2;
    if (events[mid].pos < pos) lo = mid + 1;
    else hi = mid;
  }
  if (lo == 0) return false;
  long open = events[lo - 1].open;
  if (open < 0) return false;
  open_out = open;
  close_out = idx.closes.at(open);
  return true;
}

// Ruby static_shared_names (line 3069): each static `__shared__ T name[...]` as [name, position of name].
std::vector<std::pair<std::string, long>> static_shared_names(const std::string &s) {
  std::vector<std::pair<std::string, long>> found;
  long i = 0;
  long n = (long)s.size();
  while (i < n) {
    long e = skip_literal(s, i);
    if (e >= 0) {
      i = e;
      continue;
    }
    if (word_at(s, i, "__shared__")) {
      long j = i + 10;
      long stop = j;
      while (stop < n && ch(s, stop) != '[' && ch(s, stop) != ';' && ch(s, stop) != '=') stop += 1;
      if (stop < n && ch(s, stop) == '[') {
        long k = stop;
        while (k > j && white_c(ch(s, k - 1))) k -= 1;
        long q = k;
        while (q > j && ident_c(ch(s, q - 1))) q -= 1;
        if (q < k) found.push_back({sl(s, q, k), q});
      }
      i = j;
      continue;
    }
    i += 1;
  }
  return found;
}

// Ruby shadowed_by_static? (line 3099): the use at pos is inside a range where the name is declared again.
bool shadowed_by_static(const std::map<std::string, std::vector<std::pair<long, long>>> &blocks, const std::string &tok,
                        long pos) {
  auto it = blocks.find(tok);
  if (it == blocks.end()) return false;
  for (const auto &blk : it->second)
    if (pos >= blk.first && pos < blk.second) return true;
  return false;
}

// Ruby PAREN_WORDS (line 3104) and USE_WORDS (line 3106).
const std::vector<std::string> PAREN_WORDS = {"if", "while", "for", "switch", "catch", "return", "sizeof", "decltype", "alignof"};
const std::vector<std::string> USE_WORDS = {"return", "case", "else", "do", "throw", "delete", "new", "goto", "sizeof",
                                            "co_return", "co_await", "co_yield"};

// Ruby token_positions (line 3109): the positions of the identifier tok as whole words.
std::vector<long> token_positions(const std::string &s, const std::string &tok) {
  std::vector<long> found;
  long from = 0;
  while (true) {
    long k = str_index(s, tok, from);
    if (k < 0) break;
    long e = k + (long)tok.size();
    if ((k == 0 || !ident_c(ch(s, k - 1))) && (e >= (long)s.size() || !ident_c(ch(s, e)))) found.push_back(k);
    from = e;
  }
  return found;
}

// A `,` before the type word continues a parameter list only when the list is a function definition's (a `{` follows
// its `)`, possibly through qualifiers): `f(a, b * c)` in an expression is not a declaration of c.
bool in_definition_parameters(const std::string &s, long comma) {
  long o = comma - 1;
  long depth = 0;
  while (o >= 0) {
    int c = ch(s, o);
    if (c == ')') {
      depth += 1;
    } else if (c == '(') {
      if (depth == 0) break;
      depth -= 1;
    } else if (c == ';' || c == '{' || c == '}') {
      return false;
    }
    o -= 1;
  }
  if (o < 0) return false;
  long close = matching_paren(s, o);
  if (close < 0) return false;
  long b = close + 1;
  while (b < (long)s.size() && (white_c(ch(s, b)) || ident_c(ch(s, b)))) b += 1;
  return b < (long)s.size() && ch(s, b) == '{';
}

// Ruby declares_name? (line 3122): a type word, `*` or `&` before the identifier, and `,`, `)`, `;`, `=` or `[` after.
// True when the `*` or `&` at q declares a pointer or reference (`T * name`), not an operator (`a * name[i]`): the
// type word before it must follow the start of a statement, a brace, or an opening parenthesis, possibly through
// qualifiers (const, unsigned, struct, ...). An operator (=, +=, return, ...) before the type word means an expression.
bool star_declares(const std::string &s, long q) {
  long r = q - 1;
  while (r >= 0 && white_c(ch(s, r))) r -= 1;
  if (r < 0 || !ident_c(ch(s, r))) return r >= 0 && (ch(s, r) == '*' || ch(s, r) == '&') && star_declares(s, r);
  long w = r;
  while (w >= 0 && ident_c(ch(s, w))) w -= 1;
  std::string type = sl(s, w + 1, r + 1);
  if (std::find(USE_WORDS.begin(), USE_WORDS.end(), type) != USE_WORDS.end()) return false;
  static const std::vector<std::string> QUALIFIERS = {"const", "volatile", "unsigned", "signed", "struct", "class",
                                                      "typename", "static", "extern", "__shared__", "__device__",
                                                      "__constant__", "long", "short", "int", "char", "float",
                                                      "double", "bool", "half", "half2", "float2"};
  long x = w;
  while (x >= 0 && white_c(ch(s, x))) x -= 1;
  // Qualifier words in front of the type word (`const float2 * meta`).
  while (x >= 0 && ident_c(ch(s, x))) {
    long v = x;
    while (v >= 0 && ident_c(ch(s, v))) v -= 1;
    std::string word = sl(s, v + 1, x + 1);
    if (std::find(QUALIFIERS.begin(), QUALIFIERS.end(), word) == QUALIFIERS.end()) return false;
    x = v;
    while (x >= 0 && white_c(ch(s, x))) x -= 1;
  }
  if (x < 0) return true;
  if (ch(s, x) == ',') return in_definition_parameters(s, x);
  return std::string(";{}(").find((char)ch(s, x)) != std::string::npos;
}

bool declares_name(const std::string &s, long pos, const std::string &tok) {
  long q = pos - 1;
  while (q >= 0 && white_c(ch(s, q))) q -= 1;
  if (q < 0) return false;
  if (ident_c(ch(s, q))) {
    long w = q;
    while (w >= 0 && ident_c(ch(s, w))) w -= 1;
    std::string prev = sl(s, w + 1, q + 1);
    if (std::find(USE_WORDS.begin(), USE_WORDS.end(), prev) != USE_WORDS.end()) return false;
  } else if (ch(s, q) == '*' || ch(s, q) == '&') {
    if (!star_declares(s, q)) return false;
  } else {
    return false;
  }
  long n = pos + (long)tok.size();
  while (n < (long)s.size() && white_c(ch(s, n))) n += 1;
  if (n >= (long)s.size()) return false;
  return std::string(",);=[").find((char)ch(s, n)) != std::string::npos;
}

// Ruby declaration_scope (line 3140): the range where a name declared at pos is visible, as [start, end].
bool declaration_scope(const std::string &s, long pos, std::pair<long, long> &out) {
  long o = pos - 1;
  long depth = 0;
  long open = -1;
  while (o >= 0) {
    int c = ch(s, o);
    if (c == ')') {
      depth += 1;
    } else if (c == '(') {
      if (depth == 0) {
        open = o;
        break;
      }
      depth -= 1;
    } else if (c == ';' || c == '{' || c == '}') {
      break;
    }
    o -= 1;
  }
  if (open < 0) {
    long bo = 0, bc = 0;
    if (!enclosing_block(s, pos, bo, bc)) return false;
    out = {pos, bc};
    return true;
  }
  long w = open - 1;
  while (w >= 0 && white_c(ch(s, w))) w -= 1;
  long w_end = w;
  while (w >= 0 && ident_c(ch(s, w))) w -= 1;
  std::string word = sl(s, w + 1, w_end + 1);
  if (word.empty() || std::find(PAREN_WORDS.begin(), PAREN_WORDS.end(), word) != PAREN_WORDS.end()) return false;
  long close = matching_paren(s, open);
  if (close < 0) return false;
  long b = close + 1;
  while (b < (long)s.size() && (white_c(ch(s, b)) || ident_c(ch(s, b)))) b += 1;
  if (!(b < (long)s.size() && ch(s, b) == '{')) return false;
  long bclose = matching_brace(s, b);
  if (bclose < 0) return false;
  out = {pos, bclose};
  return true;
}

// Ruby replace_dynamic_uses (line 3180): the uses of the dynamic shared arrays become typed pointers.
std::string replace_dynamic_uses(const std::string &s, const std::map<std::string, std::string> &names) {
  std::string out;
  long i = 0;
  long n = (long)s.size();
  // name => the ranges where the name is declared again (a static __shared__ array, a parameter, a local)
  std::map<std::string, std::vector<std::pair<long, long>>> blocks;
  for (const auto &sn : static_shared_names(s)) {
    if (!names.count(sn.first)) continue;
    long bo = 0, bc = 0;
    if (enclosing_block(s, sn.second, bo, bc)) blocks[sn.first].push_back({bo, bc});
  }
  for (const auto &nm : names) {
    for (long p : token_positions(s, nm.first)) {
      if (!declares_name(s, p, nm.first)) continue;
      std::pair<long, long> sc;
      if (declaration_scope(s, p, sc)) blocks[nm.first].push_back(sc);
    }
  }
  while (i < n) {
    long e = skip_literal(s, i);
    if (e >= 0) {
      out += sl(s, i, e);
      i = e;
      continue;
    }
    if (ident_c(ch(s, i)) && !(ch(s, i) >= '0' && ch(s, i) <= '9')) {
      long j = i;
      while (j < n && ident_c(ch(s, j))) j += 1;
      std::string tok = sl(s, i, j);
      long q = i - 1;
      while (q >= 0 && white_c(ch(s, q))) q -= 1;
      bool member = q >= 0 && (ch(s, q) == '.' || (ch(s, q) == '>' && q > 0 && ch(s, q - 1) == '-'));
      auto nit = names.find(tok);
      if (nit != names.end() && !member && !shadowed_by_static(blocks, tok, i)) {
        out += "((" + nit->second + " *)__nfcxx_dynshared_addr())";
        i = j;
        continue;
      }
      out += tok;
      i = j;
      continue;
    }
    out.push_back(s[(size_t)i]);
    i += 1;
  }
  return out;
}

// Ruby blank_comments (line 3337; the later of the two definitions, so it is the one in effect): each comment character
// becomes a space and a newline stays; literals stay. Positions and line numbers do not change.
std::string blank_comments(const std::string &text) {
  std::string out;
  long i = 0;
  long n = (long)text.size();
  while (i < n) {
    int c = ch(text, i);
    if (c == '/' && ch(text, i + 1) == '/') {
      while (i < n && ch(text, i) != '\n') {
        out.push_back(' ');
        i += 1;
      }
      continue;
    }
    if (c == '/' && ch(text, i + 1) == '*') {
      long close = str_index(text, "*/", i + 2);
      long stop = close < 0 ? n : close + 2;
      while (i < stop) {
        out.push_back(ch(text, i) == '\n' ? '\n' : ' ');
        i += 1;
      }
      continue;
    }
    long e = skip_literal(text, i);
    if (e >= 0) {
      out += sl(text, i, e);
      i = e;
      continue;
    }
    out.push_back((char)c);
    i += 1;
  }
  return out;
}

// Ruby String#rindex(sub, pos): the last position <= pos (a negative pos counts from the end); -1 (nil) if none.
long rindex_from(const std::string &s, char c, long pos) {
  long len = (long)s.size();
  if (pos < 0) {
    pos += len;
    if (pos < 0) return -1;
  }
  if (pos >= len) pos = len - 1;
  for (long q = pos; q >= 0; q--)
    if (s[(size_t)q] == c) return q;
  return -1;
}

// Ruby host_storage (line 3241): `static`, unless the declaration so far already has a storage keyword.
// The text with its comments and the characters of its literals as spaces (the same length): what is left is code, so a ';'
// or a word found in it is not one of a comment or of an asm string.
std::string declarations_only(const std::string &text) {
  std::string out = blank_comments(text);
  for (long i = 0; i < (long)out.size();) {
    const long e = skip_literal(out, i);
    if (e < 0) { i += 1; continue; }
    for (long k = i; k < e; k++)
      if (out[(size_t)k] != '\n') out[(size_t)k] = ' ';
    i = e;
  }
  return out;
}

std::string host_storage(const std::string &text_so_far, const std::string &kw) {
  const std::string out = declarations_only(text_so_far);
  long a = rindex_from(out, ';', (long)out.size());
  long b = rindex_from(out, '{', (long)out.size());
  long c = rindex_from(out, '}', (long)out.size());
  long start = -1;
  for (long v : {a, b, c})
    if (v >= 0 && v > start) start = v;
  std::string decl = start >= 0 ? sl(out, start + 1, (long)out.size()) : out;
  // `extern "C" void f()` cannot be static too (the literal is spaces here: extern is the declaration's last word)
  bool already = false;
  std::string word;
  for (char c2 : decl + " ") {
    if (ident_c((unsigned char)c2)) {
      word.push_back(c2);
    } else {
      if (word == "static" || word == "extern") already = true;
      word.clear();
    }
  }
  return already ? std::string() : kw;
}

// Ruby KEYWORDS_OF_CLASS (line 3289).
const std::vector<std::string> KEYWORDS_OF_CLASS = {"class", "struct", "union"};

// Ruby in_class_body? (line 3259): the output so far is inside a class, struct or union body.
bool in_class_body(const std::string &out) {
  long depth = 0;
  long j = (long)out.size() - 1;
  while (j >= 0) {
    char c = out[(size_t)j];
    if (c == '}') {
      depth += 1;
    } else if (c == '{') {
      if (depth == 0) {
        long a = rindex_from(out, ';', j - 1);
        long b = rindex_from(out, '}', j - 1);
        long d = rindex_from(out, '{', j - 1);
        long start = -1;
        for (long v : {a, b, d})
          if (v >= 0 && v > start) start = v;
        std::string head = start >= 0 ? sl(out, start + 1, j) : sl(out, 0, j);
        std::string word;
        for (char ch2 : head + " ") {
          if (ident_c((unsigned char)ch2)) {
            word.push_back(ch2);
          } else {
            if (std::find(KEYWORDS_OF_CLASS.begin(), KEYWORDS_OF_CLASS.end(), word) != KEYWORDS_OF_CLASS.end()) return true;
            word.clear();
          }
        }
        return false;
      }
      depth -= 1;
    }
    j -= 1;
  }
  return false;
}

// The host copy never runs a kernel or a device-only function, and nvcc does not compile their bodies for the host, so
// they are emptied: `{}` for a kernel (its stub, whose address the launch passes), `{ __builtin_trap(); }` for a
// device-only function. A body stays when the host may need it (a __host__ function; a constexpr one, whose value can be
// a template argument) or the declaration does (a deduced return type; a lambda; a constructor with an initializer list).
std::string drop_device_bodies(const std::string &text) {
  const std::map<long, long> dirs = directive_ends(text);
  std::string out;
  const long n = (long)text.size();
  long decl = 0;  // where the current declaration starts
  long i = 0;
  while (i < n) {
    auto d = dirs.find(i);
    if (d != dirs.end() && d->second > i) {
      out += sl(text, i, d->second);
      i = decl = d->second;
      continue;
    }
    long e = skip_literal(text, i);
    if (e >= 0) {
      out += sl(text, i, e);
      i = e;
      continue;
    }
    const int c = ch(text, i);
    if (c == ';' || c == '{' || c == '}') decl = i + 1;
    const bool global = word_at(text, i, "__global__");
    if (!global && !word_at(text, i, "__device__")) {
      out.push_back((char)c);
      i += 1;
      continue;
    }
    // the parameter list, then the body: neither may be preceded by the end of the declaration
    long lp = -1, depth = 0;
    for (long k = i; k < n && lp < 0; k++) {
      long q = skip_literal(text, k);
      if (q >= 0) { k = q - 1; continue; }
      if (word_at(text, k, "operator")) {  // its symbol may be `()`, `[]` or `=`
        k += 8;
        while (k < n && white_c(ch(text, k))) k += 1;
        if (ch(text, k) == '(') k = matching_paren(text, k) + 1;
        while (k < n && ch(text, k) != '(') k += 1;
      }
      const int x = ch(text, k);
      if (x == ';' || x == '{' || x == '}' || x == '=' || x == ']') break;
      if (x != '(') continue;
      // `__align__(8)`, `__attribute__((...))`: a qualifier's arguments, not the parameters
      long w = k;
      while (w > i && ident_c(ch(text, w - 1))) w -= 1;
      const std::string head = sl(text, w, k);
      long rp = matching_paren(text, k);
      if (rp < 0) break;
      if (head == "__align__" || head == "__attribute__" || head == "alignas" || head == "__launch_bounds__") k = rp;
      else lp = k;
    }
    long open = -1;
    if (lp >= 0) {
      const long rp = matching_paren(text, lp);
      bool init_list = false;
      for (long k = rp < 0 ? n : rp + 1; k < n; k++) {
        long q = skip_literal(text, k);
        if (q >= 0) { k = q - 1; continue; }
        const int x = ch(text, k);
        if (x == ':' && ch(text, k + 1) == ':') { k += 1; continue; }
        if (x == ':') init_list = true;
        if (x == '(') depth += 1;
        if (x == ')') depth -= 1;
        if (depth == 0 && (x == ';' || x == '}' || x == '=')) break;
        if (depth == 0 && x == '{') { open = k; break; }
      }
      if (init_list) open = -1;
    }
    const long close = open >= 0 ? matching_brace(text, open) : -1;
    if (close >= 0) {
      const std::vector<std::string> toks = tokens_of(sl(text, decl, open));
      long at = i - 1;
      while (at >= 0 && white_c(ch(text, at))) at -= 1;
      bool keep = at >= 0 && ch(text, at) == ']';
      for (const auto &t : toks)
        if (t == "__host__" || t == "constexpr" || t == "consteval" || t == "auto") keep = true;
      // a body with a macro the rest of the unit may use, or with a part of a conditional (an #ifdef whose branches
      // each open the function), stays: its directives go with it
      long nest = 0;
      for (auto s = dirs.lower_bound(i); s != dirs.end() && s->first < close && !keep; ++s) {
        const std::string line = sl(text, s->first, s->second);
        long k = str_index(line, "#", 0) + 1;
        while (white_c(ch(line, k))) k += 1;
        long m = k;
        while (ident_c(ch(line, m))) m += 1;
        const std::string word = sl(line, k, m);
        if (word.compare(0, 2, "if") == 0) nest += 1;
        else if (word == "endif") nest -= 1;
        if (word == "define" || word == "undef" || nest < 0 || (nest == 0 && word.compare(0, 2, "el") == 0)) keep = true;
      }
      if (nest != 0) keep = true;
      if (!keep) {
        out += sl(text, i, open) + (global ? "{" : "{ __builtin_trap(); ");
        for (long k = open; k < close; k++)
          if (ch(text, k) == '\n') out.push_back('\n');
        out.push_back('}');
        i = decl = close + 1;
        continue;
      }
    }
    out += sl(text, i, i + 10);
    i += 10;
  }
  return out;
}

// The declarator of a __device__ function whose parameter list opens at `open`: its name with the number of its parameters
// ("scale/2"), and what follows the list: '{' a definition, ';' a prototype, 0 anything else.
std::pair<std::string, char> device_declarator(const std::string &text, long open) {
  const long n = (long)text.size();
  long e = open;
  while (e > 0 && white_c((unsigned char)text[(size_t)e - 1])) e -= 1;
  long b = e;
  while (b > 0 && ident_c((unsigned char)text[(size_t)b - 1])) b -= 1;
  long depth = 0, params = 0, i = open;
  bool any = false;
  while (i < n) {
    const long lit = skip_literal(text, i);
    if (lit >= 0) { i = lit; continue; }
    const char c = text[(size_t)i];
    if (c == '(' || c == '<' || c == '[' || c == '{') depth += 1;
    else if (c == ')' || c == '>' || c == ']' || c == '}') depth -= 1;
    else if (depth == 1 && c == ',') params += 1;
    if (!white_c((unsigned char)c) && i > open && depth > 0) any = true;
    i += 1;
    if (depth == 0) break;
  }
  if (sl(text, open + 1, i - 1).find("void") != std::string::npos && strip(sl(text, open + 1, i - 1)) == "void") any = false;
  while (i < n && (white_c((unsigned char)text[(size_t)i]) || ident_c((unsigned char)text[(size_t)i]))) i += 1;  // noexcept
  const char after = i < n && (text[(size_t)i] == '{' || text[(size_t)i] == ';') ? text[(size_t)i] : 0;
  return {sl(text, b, e) + "/" + std::to_string(any ? params + 1 : 0), after};
}

// The __device__ functions (device_declarator's keys) that the text defines.
std::set<std::string> defined_device_functions(const std::string &text) {
  std::set<std::string> out;
  const long n = (long)text.size();
  for (long i = 0; i < n;) {
    const long e = skip_literal(text, i);
    if (e >= 0) { i = e; continue; }
    if (word_at(text, i, "__device__")) {
      long k = i + 10;
      while (k < n && std::string("(=;{").find(text[(size_t)k]) == std::string::npos) k += 1;
      if (k < n && text[(size_t)k] == '(') {
        const auto d = device_declarator(text, k);
        if (d.second == '{') out.insert(d.first);
      }
      i += 10;
      continue;
    }
    i += 1;
  }
  return out;
}

// Ruby host_linkage (line 3291): the host copy of a unit: kernels and __device__ functions get internal linkage. A
// __device__ prototype whose function another unit defines (-flto, docs/notes/cuda-lto.md) has no definition to be
// internal: it is a weak external here. Only device code calls it, and the host copy of device code never runs. A
// __host__ __device__ prototype stays static, so that the host compile reports it: host code could call that one.
std::string host_linkage(const std::string &text) {
  const std::set<std::string> defined = defined_device_functions(text);
  std::string out;
  auto on_directive = [&](long at) {  // in a # line, or a line that continues one
    for (;;) {
      long b = at;
      while (b > 0 && text[(size_t)b - 1] != '\n') b -= 1;
      long f = b;
      while (f < (long)text.size() && (text[(size_t)f] == ' ' || text[(size_t)f] == '\t')) f += 1;
      if (ch(text, f) == '#') return true;
      if (b < 2 || text[(size_t)b - 2] != '\\') return false;
      at = b - 1;
    }
  };
  long i = 0;
  long n = (long)text.size();
  const std::string word = "__global__";
  while (i < n) {
    long e = skip_literal(text, i);
    if (e >= 0) {
      out += sl(text, i, e);
      i = e;
      continue;
    }
    if (sl_n(text, i, (long)word.size()) == word && !(i > 0 && ident_c(ch(text, i - 1))) &&
        !ident_c(ch(text, i + (long)word.size()))) {
      out += host_storage(out, "static");
      i += (long)word.size();
      continue;
    }
    // A device variable: the host's object is its symbol (cudaMemcpyToSymbol). Without -flto the device code of the unit is a
    // program of its own, so the symbol is the unit's own too. With it (--exports) the declaration keeps its linkage.
    if ((word_at(text, i, "__device__") || word_at(text, i, "__constant__")) && !on_directive(i) && !in_class_body(out)) {
      const std::string so_far = declarations_only(out);
      const long size = (long)so_far.size();
      const long from = std::max({rindex_from(so_far, ';', size), rindex_from(so_far, '}', size), rindex_from(so_far, '{', size)}) + 1;
      long end = i, depth = 0;
      while (end < n && !(depth == 0 && text[(size_t)end] == ';')) {
        const long lit = skip_literal(text, end);
        if (lit >= 0) { end = lit; continue; }
        const char c = text[(size_t)end];
        if (c == '(' || c == '[' || c == '{') depth += 1;
        if (c == ')' || c == ']' || c == '}') depth -= 1;
        if (depth < 0) break;
        end += 1;
      }
      std::string head = sl(so_far, from, size);
      // (a directive line before the declaration is not a part of it)
      std::string code;
      for (const auto &l : ruby_split_nl(head))
        if (lstrip_str(l).compare(0, 1, "#") != 0) code += l + "\n";
      DeviceVar var;
      if (device_var_decl(code + " " + sl(text, i, end) + ";", var)) {
        if (!g_exports && !var.is_extern && !var.is_static && !var.is_inline) out += "static ";
        const long w = word_at(text, i, "__device__") ? 10 : 12;
        out += sl(text, i, i + w);
        i += w;
        continue;
      }
    }
    // A __device__ function (not a variable): its host copy is static too.
    if (sl_n(text, i, 8) == "__device" && !(i > 0 && ident_c(ch(text, i - 1))) && sl_n(text, i, 10) == "__device__" &&
        !ident_c(ch(text, i + 10))) {
      long j = i + 10;
      while (j < n && (ch(text, j) == ' ' || ch(text, j) == '\n' || ch(text, j) == '\t')) j += 1;
      long k = j;
      while (k < n && std::string("(=;{").find((char)ch(text, k)) == std::string::npos) k += 1;
      if (k < n && ch(text, k) == '(') {
        // `__device__ static T f(...)`: the keyword after the qualifier already gives the storage class.
        bool after_static = sl_n(text, j, 6) == "static" && !ident_c(ch(text, j + 6));
        // `[&] __device__ (...) {...}`: a device lambda. Its qualifier goes.
        long p = (long)out.size() - 1;
        while (p >= 0 && white_c((unsigned char)out[(size_t)p])) p -= 1;
        bool lambda = p >= 0 && out[(size_t)p] == ']';
        // `template <> __device__ float f<half>(...)`: an explicit specialization takes no storage class (C++ rejects it).
        bool explicit_spec = false;
        {
          size_t end = out.size();
          while (end > 0 && white_c((unsigned char)out[end - 1])) end -= 1;
          size_t from = end > 16 ? end - 16 : 0;
          std::string tail = out.substr(from, end - from);
          for (const char *hdr : {"template <>", "template<>"}) {
            size_t h = std::string(hdr).size();
            if (tail.size() >= h && tail.compare(tail.size() - h, h, hdr) == 0) explicit_spec = true;
          }
        }
        // `extern __device__ T f(...);`: neither `extern static` nor `static extern` is a declaration
        size_t tail_end = out.size();
        while (tail_end > 0 && white_c((unsigned char)out[tail_end - 1])) tail_end -= 1;
        const bool extern_before = tail_end >= 6 && out.compare(tail_end - 6, 6, "extern") == 0 &&
                                   (tail_end == 6 || !ident_c((unsigned char)out[tail_end - 7]));
        const bool extern_after = word_at(text, j, "extern") && ch(text, j + 6) != '"';
        const bool plain = !(after_static || lambda || explicit_spec || in_class_body(out));
        if (plain && (extern_before || extern_after)) {
          if (extern_before) out.erase(tail_end - 6, 6);
          if (extern_after) {
            i = j + 6;
          } else {
            i += 10;
          }
        } else {
          i += 10;
        }
        if (plain) {
          const std::string so_far = declarations_only(out);
          const long size = (long)so_far.size();
          const long a = rindex_from(so_far, ';', size), b = rindex_from(so_far, '}', size), c = rindex_from(so_far, '{', size);
          const std::string head = sl(so_far, std::max({a, b, c}) + 1, size) + " " + blank_comments(sl(text, i, k));
          bool other_unit = false;
          // -flto: a __host__ __device__ function of external linkage is that on the host too, so host code of another unit
          // can call it
          bool host_too = false;
          if (g_exports) {
            bool local = false;
            for (const auto &tk : tokens_of(head)) {
              host_too = host_too || tk == "__host__";
              local = local || tk == "template" || tk == "inline" || tk == "__inline__" || tk == "__forceinline__" ||
                      tk == "constexpr" || tk == "static" || tk == "operator" || tk == "friend";
            }
            host_too = host_too && !local;
          }
          if (host_too) continue;
          const auto d = device_declarator(text, k);
          if (d.second == ';' && !defined.count(d.first)) {
            other_unit = true;
            for (const auto &tk : tokens_of(head))
              if (tk == "template" || tk == "inline" || tk == "__inline__" || tk == "__forceinline__" || tk == "constexpr" ||
                  tk == "static" || tk == "__host__" || tk == "operator")
                other_unit = false;
          }
          out += other_unit ? "extern __attribute__((weak))" : host_storage(out, "static");
        }
        continue;
      }
    }
    out.push_back(text[(size_t)i]);
    i += 1;
  }
  return out;
}

// Ruby system_path? (line 2123) uses File.expand_path: an absolute, normalized path.
std::string expand_path(const std::string &path) {
  std::error_code ec;
  std::filesystem::path p = std::filesystem::absolute(std::filesystem::path(path), ec);
  if (ec) return path;
  return p.lexically_normal().string();
}

// Ruby File.dirname (for a path given on the command line).
std::string dirname_of(const std::string &path) {
  size_t p = path.find_last_of('/');
  if (p == std::string::npos) return ".";
  if (p == 0) return "/";
  return path.substr(0, p);
}

// Ruby find_include (line 2128): a quoted include is looked up beside the including file first, then in -I.
bool find_include(const std::string &dir, const std::string &name, bool quoted, std::string &path_out) {
  std::vector<std::string> cands;
  if (quoted) cands.push_back(dir + "/" + name);
  for (const auto &d : g_incdirs) cands.push_back(d + "/" + name);
  for (const auto &c : cands) {
    std::error_code ec;
    if (std::filesystem::is_regular_file(c, ec) && !system_path(expand_path(c))) {
      path_out = c;
      return true;
    }
  }
  return false;
}

// Ruby read: the whole file as bytes (File.open(path, "rb") { |f| f.read }).
bool read_file(const std::string &path, std::string &out) {
  FILE *f = std::fopen(path.c_str(), "rb");
  if (!f) return false;
  out.clear();
  char buf[65536];
  size_t got;
  while ((got = std::fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, got);
  std::fclose(f);
  return true;
}

static bool g_scan_op_wanted = false;   // the unit names ExclusiveScan: see expand_includes
// whether text has word as a whole identifier
static bool word_in(const std::string &text, const std::string &word) {
  for (size_t p = text.find(word); p != std::string::npos; p = text.find(word, p + 1)) {
    const auto id = [](char c) { return std::isalnum((unsigned char)c) || c == '_'; };
    if ((p == 0 || !id(text[p - 1])) && (p + word.size() >= text.size() || !id(text[p + word.size()]))) return true;
  }
  return false;
}
// Ruby expand_includes (line 2135): the quoted and -I includes of a unit are expanded in place, once per file.
std::string expand_includes(const std::string &text, const std::string &dir, int depth, std::map<std::string, bool> &seen) {
  if (depth > 8) return text;
  std::string out;
  long last = 0;
  for (const auto &pc : top_pieces(text)) {
    if (pc.kind != "pp") continue;
    std::string rest = strip(sl(text, pc.st, pc.en));
    size_t hp = rest.find('#');
    if (hp != std::string::npos) rest.erase(hp, 1);
    rest = strip(rest);
    if (rest.compare(0, 7, "include") != 0) continue;
    std::string q = strip(rest.size() >= 7 ? rest.substr(7) : std::string());
    bool quoted = !q.empty() && q[0] == '"';
    if (!(quoted || (!q.empty() && q[0] == '<'))) continue;
    std::string after = q.size() >= 1 ? q.substr(1) : std::string();
    size_t dl = after.find(quoted ? '"' : '>');
    std::string name = dl == std::string::npos ? after : after.substr(0, dl);
    std::string path;
    if (!find_include(dir, name, quoted, path)) {
      // CUB's umbrella header in a unit that scans with its own operator: the shim's kernels for it follow the include
      if (g_scan_op_wanted && name == "cub/cub.cuh" && find_include(dir, "cub/device/device_scan_op.cuh", false, path) &&
          !seen.count(expand_path(path))) {
        seen[expand_path(path)] = true;
        std::string inc;
        if (!read_file(path, inc)) refuse("cannot read " + path);
        if (!g_hip_mode) inc = dynamic_shared_rewrite(strip_launch_bounds(g_device_mode ? blank_comments(inc) : inc));
        out += sl(text, last, pc.en) + "\n" + expand_includes(inc, dirname_of(path), depth + 1, seen) + "\n";
        last = pc.en;
      }
      continue;
    }
    std::string key = expand_path(path);
    out += sl(text, last, pc.st);
    if (seen.count(key)) {
      out += "\n";
    } else {
      seen[key] = true;
      // The same two rewrites as the main file: a header of the backend has __launch_bounds__ in front of its
      // template kernels, which kernel_template would not match.
      std::string inc;
      if (!read_file(path, inc)) refuse("cannot read " + path);
      if (!g_hip_mode) inc = dynamic_shared_rewrite(strip_launch_bounds(g_device_mode ? blank_comments(inc) : inc));
      out += "\n" + expand_includes(inc, dirname_of(path), depth + 1, seen) + "\n";
    }
    last = pc.en;
  }
  out += sl(text, last, (long)text.size());
  return out;
}

// Ruby split("\n") (no limit): the fields, with trailing empty fields removed.
std::vector<std::string> ruby_split_nl(const std::string &text) {
  std::vector<std::string> v = split_lines_keep(text);
  while (!v.empty() && v.back().empty()) v.pop_back();
  return v;
}

// ---- embedded tables (generated from the Ruby text by tools/cuda-rewrite/gen-tables.sh) ------------------------------
struct TblEntry {
  const char *key;
  const char *val;
};
#include "tables.inc"

// Ruby VECTOR_DEFS, BUILTIN_DEFS and DEVICE_BUILTINS as insertion-ordered lists (a Ruby Hash keeps its order).
const std::vector<std::pair<std::string, std::string>> &table_vec(const TblEntry *t, size_t n) {
  static std::map<const TblEntry *, std::vector<std::pair<std::string, std::string>>> cache;
  auto it = cache.find(t);
  if (it != cache.end()) return it->second;
  std::vector<std::pair<std::string, std::string>> v;
  for (size_t i = 0; i < n; i++) v.push_back({t[i].key, t[i].val});
  return cache[t] = v;
}
const std::vector<std::pair<std::string, std::string>> &vector_defs_table() {
  static const std::vector<std::pair<std::string, std::string>> &v =
      table_vec(VECTOR_DEFS_TBL, sizeof(VECTOR_DEFS_TBL) / sizeof(VECTOR_DEFS_TBL[0]));
  return v;
}
// The hand-written builtins (builtins.inc): one text for the space-separated names of its key.
static const TblEntry BUILTINS_HAND[] = {
#include "builtins.inc"
};
const std::vector<std::pair<std::string, std::string>> &builtin_defs_table() {
  static const std::vector<std::pair<std::string, std::string>> v = [] {
    auto t = table_vec(BUILTIN_DEFS_TBL, sizeof(BUILTIN_DEFS_TBL) / sizeof(BUILTIN_DEFS_TBL[0]));
    for (const TblEntry &e : BUILTINS_HAND) {
      std::istringstream names(e.key);
      for (std::string name; names >> name;) {
        auto it = std::find_if(t.begin(), t.end(), [&](const auto &kv) { return kv.first == name; });
        // a text about half2 comes after the type's own definition
        const bool half2 = std::string(e.val).find("__half2") != std::string::npos;
        if (it != t.end() && !half2) {
          it->second = e.val;
        } else {
          if (it != t.end()) t.erase(it);
          t.push_back({name, e.val});
        }
      }
    }
    return t;
  }();
  return v;
}
const std::vector<std::pair<std::string, std::string>> &device_builtins_table() {
  static const std::vector<std::pair<std::string, std::string>> &v =
      table_vec(DEVICE_BUILTINS_TBL, sizeof(DEVICE_BUILTINS_TBL) / sizeof(DEVICE_BUILTINS_TBL[0]));
  return v;
}

// Ruby hash lookup: the value of key, or false (Ruby nil).
bool lookup_def(const std::vector<std::pair<std::string, std::string>> &tbl, const std::string &key, std::string &out) {
  for (const auto &kv : tbl)
    if (kv.first == key) {
      out = kv.second;
      return true;
    }
  return false;
}

// Ruby DEVICE_AXES (line 1520).
const std::vector<std::string> DEVICE_AXES = {"x", "y", "z"};

// True when the expression X may do more than give a value: an assignment, ++ or --, or a call of anything that is not a cast. What
// the callee does is not known here, so every call counts.
bool may_have_effects(const std::string &x) {
  static const std::set<std::string> harmless = {"bool", "char", "short", "int", "long", "float", "double", "unsigned", "signed", "size_t",
                                                 "sizeof", "alignof", "static_cast", "reinterpret_cast", "const_cast"};
  const long n = (long)x.size();
  for (long i = 0; i < n;) {
    const long e = skip_literal(x, i);
    if (e >= 0) {
      i = e;
      continue;
    }
    const int c = ch(x, i), next = ch(x, i + 1);
    if ((c == '+' || c == '-') && next == c) return true;
    if (c == '=') {
      if (next == '=') {
        i += 2;
        continue;
      }
      const int prev = i > 0 ? ch(x, i - 1) : 0;
      const bool shift = (prev == '<' || prev == '>') && i > 1 && ch(x, i - 2) == prev;
      if (shift || !(prev == '!' || prev == '<' || prev == '>')) return true;
    }
    if (!ident_c(c)) {
      i += 1;
      continue;
    }
    long j = i;
    while (j < n && ident_c(ch(x, j))) j += 1;
    const bool cast = harmless.count(sl(x, i, j)) > 0;
    i = j;
    while (j < n && white_c(ch(x, j))) j += 1;
    if (ch(x, j) == '<') {
      // name<T>(...): the brackets of a comparison do not close in front of a parenthesis
      long k = j + 1, depth = 1;
      while (k < n && depth > 0 && ch(x, k) != '(' && ch(x, k) != '&' && ch(x, k) != '|') {
        if (ch(x, k) == '<') depth += 1;
        if (ch(x, k) == '>') depth -= 1;
        k += 1;
      }
      if (depth == 0) {
        while (k < n && white_c(ch(x, k))) k += 1;
        if (ch(x, k) == '(' && !cast) return true;
      }
    }
    if (ch(x, j) == '(' && !cast) return true;
  }
  return false;
}

// Ruby rewrite_builtins (line 1528): threadIdx.x and the others become calls of the intrinsics, and the syncthreads and
// syncwarp spellings become the nfcxx names.
std::string rewrite_builtins(const std::string &t) {
  std::string out;
  long i = 0;
  long n = (long)t.size();
  while (i < n) {
    long e = skip_literal(t, i);
    if (e >= 0) {
      out += sl(t, i, e);
      i = e;
      continue;
    }
    // `extern __shared__ T x[];` is a shared-memory declaration: the prelude's static replaces both words
    if (word_at(t, i, "extern")) {
      long j = i + 6;
      while (j < n && (ch(t, j) == ' ' || ch(t, j) == '\t' || ch(t, j) == '\n')) j += 1;
      if (word_at(t, j, "__shared__")) {
        i = j;
        continue;
      }
    }
    // the argument of an assume is not evaluated: one that may have side effects says nothing, as in clang
    if (word_at(t, i, "__builtin_assume") && ch(t, i + 16) == '(') {
      const long close = matching_paren(t, i + 16);
      if (close > 0 && may_have_effects(sl(t, i + 17, close))) {
        out += "((void)0)";
        i = close + 1;
        continue;
      }
    }
    if (word_at(t, i, "__syncthreads") && ch(t, i + 13) == '(') {
      out += "__nfcxx_syncthreads";
      i += 13;
      continue;
    }
    // __syncwarp(mask) is the warp barrier of the mask; __syncwarp() is the full warp (CUDA's default mask)
    if (word_at(t, i, "__syncwarp") && ch(t, i + 10) == '(') {
      out += "__nfcxx_syncwarp(";
      long j = i + 11;
      while (j < n && white_c(ch(t, j))) j += 1;
      if (ch(t, j) == ')') out += "0xffffffffu";
      i += 11;
      continue;
    }
    bool hit = false;
    for (const auto &kv : device_builtins_table()) {
      if (hit || !word_at(t, i, kv.first)) continue;
      long j = i + (long)kv.first.size();
      if (!(ch(t, j) == '.' && (ch(t, j + 1) == 'x' || ch(t, j + 1) == 'y' || ch(t, j + 1) == 'z') && !ident_c(ch(t, j + 2))))
        continue;
      out += "__nfcxx_" + kv.second + "_" + std::string(1, (char)ch(t, j + 1)) + "()";
      i = j + 2;
      hit = true;
    }
    if (hit) continue;
    out.push_back(t[(size_t)i]);
    i += 1;
  }
  return out;
}

// Ruby device_decls (line 1577): the extern declarations of the builtins' intrinsics.
std::string device_decls() {
  std::vector<std::string> decls;
  for (const auto &kv : device_builtins_table())
    for (const char *a : {"x", "y", "z"})
      decls.push_back("extern \"C\" unsigned __nfcxx_" + kv.second + "_" + a + "(void);");
  return join(decls, "\n");
}

}  // namespace

// The command line of the Ruby script (line 3371): -I DIR, --device, --kernels=FILE, --edg-launches, FILE.cu.
int usage() {
  std::fprintf(stderr, "usage: cuda-rewrite [--device [--kernels=FILE] [--exports] | --hip] [--edg-launches] [--obfuscate=SEED] FILE.cu\n");
  return 2;
}

// The close of the bracket at s[open] (`(`, `[` or `{`), skipping literals; -1 if none.
long matching_close(const std::string &s, long open) {
  char o = ch(s, open);
  char c = o == '(' ? ')' : o == '[' ? ']' : '}';
  long depth = 0;
  long n = (long)s.size();
  for (long i = open; i < n;) {
    long e = skip_literal(s, i);
    if (e >= 0) {
      i = e;
      continue;
    }
    if (ch(s, i) == o) depth += 1;
    if (ch(s, i) == c) {
      depth -= 1;
      if (depth == 0) return i;
    }
    i += 1;
  }
  return -1;
}

// The literal values of the pack `pack` (`template <int... pack, ...>`) at the calls of the template function whose
// header is the nearest one before pos (softmax.cu: `launch_soft_max_kernels<32, 64, ...>(...)`). Every call must pass
// the same literal values; a non-literal argument, or calls that differ, is refused: the instances are not known.
std::vector<std::string> pack_values_at(const std::string &text, long pos, const std::string &pack) {
  long hdr = -1, hdr_end = -1;
  for (long k = pos; k >= 0 && hdr < 0; k--) {
    if (!word_at(text, k, "template")) continue;
    long lt = k + 8;
    while (lt < (long)text.size() && text[(size_t)lt] == ' ') lt += 1;
    if (ch(text, lt) != '<') continue;
    long gt = str_index(text, ">", lt);
    if (gt < 0) continue;
    if (str_index(sl(text, lt, gt), "... " + pack, 0) >= 0) {
      hdr = k;
      hdr_end = gt;
    }
  }
  if (hdr < 0) refuse("pack " + pack + " at line " + std::to_string(line_of(text, pos)) + " has no enclosing template header");
  long lp = str_index(text, "(", hdr_end);
  if (lp < 0) refuse("pack " + pack + ": no function after its template header");
  long nm_end = lp;
  while (nm_end > 0 && (text[(size_t)nm_end - 1] == ' ' || text[(size_t)nm_end - 1] == '\n')) nm_end -= 1;
  long nm_start = nm_end;
  while (nm_start > 0 && ident_c(ch(text, nm_start - 1))) nm_start -= 1;
  std::string fn = sl(text, nm_start, nm_end);
  std::vector<std::vector<std::string>> calls;
  for (long k = 0; k < (long)text.size(); k++) {
    if (!word_at(text, k, fn)) continue;
    long p = k + (long)fn.size();
    if (ch(text, p) != '<') continue;
    long gt = str_index(text, ">", p);
    if (gt < 0) refuse("pack " + pack + ": unterminated template argument list of " + fn);
    std::vector<std::string> vals;
    for (auto &a : split_top(sl(text, p + 1, gt))) {
      std::string v = strip(a);
      bool digits = !v.empty();
      for (char c : v)
        if (c < '0' || c > '9') digits = false;
      if (!digits) refuse("pack " + pack + ": " + fn + " is called with a non-literal template argument '" + v + "'");
      vals.push_back(v);
    }
    calls.push_back(vals);
  }
  if (calls.empty()) refuse("pack " + pack + ": " + fn + " is never called, so its values are not known");
  for (const auto &c : calls)
    if (c != calls[0])
      refuse("pack " + pack + ": " + fn + " is called with different literal values, so one set of instances is not known");
  return calls[0];
}

// A generic lambda whose only calls pass literal std::integral_constant values (ssm-conv.cu: `auto launch_kernel =
// [&](auto NC) { constexpr int kNC = decltype(NC)::value; ... }`, called from a switch with 3, 4, 5, 9, 15). Each call is
// replaced by the lambda body with the parameter substituted (decltype(NC)::value becomes the literal, NC the
// integral_constant), so every launch in it is an ordinary launch with a local constant, one instance per value. The
// definition is removed. A call that does not pass a literal, or a lambda with no calls, is refused by name.
std::string inline_generic_lambdas(const std::string &text) {
  std::string out = text;
  for (;;) {
    long n = (long)out.size();
    long def_start = -1, def_end = -1, body_open = -1, body_close = -1;
    std::string name, param;
    std::vector<std::string> params;
    for (long k = 0; k < n && def_start < 0; k++) {
      long e = skip_literal(out, k);
      if (e >= 0) {
        k = e - 1;
        continue;
      }
      if (!word_at(out, k, "auto")) continue;
      long p = k + 4;
      while (p < n && (ch(out, p) == ' ' || ch(out, p) == '\t')) p += 1;
      long q = p;
      while (q < n && ident_c(ch(out, q))) q += 1;
      if (q == p) continue;
      std::string nm = sl(out, p, q);
      long r = q;
      while (r < n && (ch(out, r) == ' ' || ch(out, r) == '\t')) r += 1;
      if (ch(out, r) != '=') continue;
      r += 1;
      while (r < n && (ch(out, r) == ' ' || ch(out, r) == '\t')) r += 1;
      if (ch(out, r) != '[') continue;
      long cap_close = matching_close(out, r);
      if (cap_close < 0) continue;
      long lp = cap_close + 1;
      while (lp < n && (ch(out, lp) == ' ' || ch(out, lp) == '\t')) lp += 1;
      if (ch(out, lp) != '(') continue;
      long rp = matching_close(out, lp);
      if (rp < 0) continue;
      std::string inside = sl(out, lp + 1, rp);
      // The parameter list is `auto P` or `auto P, auto Q, ...` (each a tag or a constant, the calls say which).
      std::vector<std::string> pns;
      bool all_auto = true;
      for (const auto &part : split_top(inside)) {
        std::string pt = strip(part);
        if (pt.compare(0, 5, "auto ") != 0) all_auto = false;
        else pns.push_back(strip(pt.substr(5)));
      }
      if (!all_auto || pns.empty()) continue;
      bool named = true;
      for (const auto &pn : pns)
        if (pn.empty()) named = false;
      if (!named) continue;
      // An optional trailing return type (`-> bool`) may sit between the parameter list and the body.
      long bo = rp + 1;
      while (bo < n && (ch(out, bo) == ' ' || ch(out, bo) == '\n' || ch(out, bo) == '\t')) bo += 1;
      if (sl(out, bo, bo + 2) == "->") {
        bool ret_ok = true;
        for (long t = bo; t < n && ch(out, t) != '{'; t++) {
          char c = ch(out, t);
          if (!(c == '-' || c == '>' || c == ' ' || c == '\t' || ident_c(c))) ret_ok = false;
        }
        if (!ret_ok) continue;
        bo = str_index(out, "{", rp);
        if (bo < 0) continue;
      }
      if (ch(out, bo) != '{') continue;
      long bc = matching_close(out, bo);
      if (bc < 0) continue;
      std::string body = sl(out, bo, bc + 1);
      // The parameter is used either as decltype(P)::value or as a bare name (concat.cu: `concat_non_cont<T, dim>`, where
      // the integral_constant converts to its value in a constant expression).
      bool bare_use = false, used = false;
      for (const auto &pn : pns) {
        for (size_t i = body.find(pn); i != std::string::npos && !bare_use; i = body.find(pn, i + 1))
          if ((i == 0 || !ident_c((unsigned char)body[i - 1])) &&
              (i + pn.size() >= body.size() || !ident_c((unsigned char)body[i + pn.size()])))
            bare_use = true;
        if (body.find("decltype(" + pn + ")::value") != std::string::npos) used = true;
      }
      if (!used && !bare_use) continue;
      long de = bc + 1;
      while (de < n && (ch(out, de) == ' ' || ch(out, de) == '\t')) de += 1;
      if (ch(out, de) != ';') continue;
      def_start = k;
      def_end = de + 1;
      body_open = bo;
      body_close = bc;
      name = nm;
      params = pns;
      param = pns[0];
    }
    if (def_start < 0) break;
    // The definition takes its qualifier with it (`const auto launch = [&](auto P) {...};` leaves no `const` behind).
    for (const char *kw : {"constexpr", "const"}) {
      long kl = (long)std::string(kw).size();
      long back = def_start;
      while (back > 0 && (ch(out, back - 1) == ' ' || ch(out, back - 1) == '\t')) back -= 1;
      if (back - kl >= 0 && sl(out, back - kl, back) == kw && (back - kl == 0 || !ident_c(ch(out, back - kl - 1)))) {
        def_start = back - kl;
        break;
      }
    }

    // A fold over a pack: `(name(std::integral_constant<int, P>{}) || ...)`, where P is a pack of the enclosing template.
    // Its values are the literal template arguments of that template's one call (pack_values_at). The fold becomes one
    // instance per value, each an immediately-invoked lambda with the body inlined, joined with ||; the definition goes.
    {
      long fold_s = -1, fold_e = -1;
      std::string pack;
      std::string key = "std::integral_constant<int, ";
      for (long k = 0; k < n && fold_s < 0 && params.size() == 1; k++) {
        if (k >= def_start && k < def_end) {
          k = def_end - 1;
          continue;
        }
        long e = skip_literal(out, k);
        if (e >= 0) {
          k = e - 1;
          continue;
        }
        if (!word_at(out, k, name)) continue;
        long p = k + (long)name.size();
        while (p < n && (ch(out, p) == ' ' || ch(out, p) == '\t')) p += 1;
        if (ch(out, p) != '(') continue;
        long q = p + 1;
        while (q < n && (ch(out, q) == ' ' || ch(out, q) == '\t')) q += 1;
        if (sl(out, q, q + (long)key.size()) != key) continue;
        q += (long)key.size();
        long r = q;
        while (r < n && ident_c(ch(out, r))) r += 1;
        std::string pk = sl(out, q, r);
        if (pk.empty() || sl(out, r, r + 3) != ">{}") continue;
        r += 3;
        if (ch(out, r) != ')') continue;
        r += 1;
        while (r < n && (ch(out, r) == ' ' || ch(out, r) == '\t')) r += 1;
        if (sl(out, r, r + 6) != "|| ...") continue;
        long fc = r + 6;
        while (fc < n && (ch(out, fc) == ' ' || ch(out, fc) == '\t')) fc += 1;
        if (ch(out, fc) != ')') continue;
        long fo = k - 1;
        while (fo >= 0 && (ch(out, fo) == ' ' || ch(out, fo) == '\t' || ch(out, fo) == '\n')) fo -= 1;
        if (ch(out, fo) != '(') continue;
        fold_s = fo;
        fold_e = fc + 1;
        pack = pk;
      }
      if (fold_s >= 0) {
        std::vector<std::string> vals = pack_values_at(out, fold_s, pack);
        if (vals.empty()) refuse("pack " + pack + " of generic lambda " + name + " has no values");
        std::string inner = sl(out, body_open + 1, body_close);
        std::string dec = "decltype(" + param + ")::value";
        std::string joined;
        for (const auto &v : vals) {
          std::string r;
          for (size_t i = 0; i < inner.size();) {
            if (inner.compare(i, dec.size(), dec) == 0) {
              r += v;
              i += dec.size();
              continue;
            }
            if (inner.compare(i, param.size(), param) == 0 && (i == 0 || !ident_c((unsigned char)inner[i - 1])) &&
                (i + param.size() >= inner.size() || !ident_c((unsigned char)inner[i + param.size()]))) {
              r += "std::integral_constant<int, " + v + ">";
              i += param.size();
              continue;
            }
            r.push_back(inner[i]);
            i += 1;
          }
          if (!joined.empty()) joined += " || ";
          joined += "([=]() -> bool {" + r + "})()";
        }
        std::string rep = "(" + joined + ")";
        // Replace the fold and remove the definition; the two ranges are disjoint.
        std::string next;
        if (fold_s > def_start) {
          next = out.substr(0, (size_t)def_start) + out.substr((size_t)def_end, (size_t)(fold_s - def_end)) + rep +
                 out.substr((size_t)fold_e);
        } else {
          next = out.substr(0, (size_t)fold_s) + rep + out.substr((size_t)fold_e, (size_t)(def_start - fold_e)) +
                 out.substr((size_t)def_end);
        }
        out = next;
        continue;
      }
    }

    // Every call of the lambda must pass a literal integral_constant; each call is one instance.
    struct Call {
      long start, end;
      std::vector<std::string> values;
    };
    std::vector<Call> calls;
    for (long k = 0; k < n; k++) {
      if (k >= def_start && k < def_end) {
        k = def_end - 1;
        continue;
      }
      long e = skip_literal(out, k);
      if (e >= 0) {
        k = e - 1;
        continue;
      }
      if (!word_at(out, k, name)) continue;
      long p = k + (long)name.size();
      while (p < n && (ch(out, p) == ' ' || ch(out, p) == '\t')) p += 1;
      if (ch(out, p) != '(') continue;
      long close = matching_close(out, p);
      if (close < 0) continue;
      // Each argument is a literal std::integral_constant<int, V>{} (or <bool, V>), or std::true_type{} / std::false_type{}.
      std::vector<std::string> vals;
      for (const auto &arg : split_top(sl(out, p + 1, close))) {
        std::string flat;
        for (char c : arg)
          if (c != ' ' && c != '\t' && c != '\n') flat.push_back(c);
        std::string val;
        if (flat == "std::true_type{}" || flat == "std::true_type()") val = "true";
        else if (flat == "std::false_type{}" || flat == "std::false_type()") val = "false";
        else {
          std::string key = "std::integral_constant<";
          bool ok = flat.compare(0, key.size(), key) == 0;
          size_t gt = ok ? flat.find('>', key.size()) : std::string::npos;
          if (gt == std::string::npos) ok = false;
          else {
            std::string inner = flat.substr(key.size(), gt - key.size());
            std::string tail = flat.substr(gt + 1);
            size_t comma = inner.find(',');
            if (comma == std::string::npos) ok = false;
            else {
              std::string type = inner.substr(0, comma), v = inner.substr(comma + 1);
              if (type != "int" && type != "bool") ok = false;
              if (type == "bool") ok = ok && (v == "true" || v == "false");
              else
                for (char c : v)
                  if (c < '0' || c > '9') ok = false;
              if (ok && (tail == "{}" || tail == "()")) val = v;
              else ok = false;
            }
          }
          if (!ok)
            refuse("generic lambda " + name + " at line " + std::to_string(line_of(out, k)) +
                   " is called with an argument that is not a literal std::integral_constant<int, V>{}");
        }
        vals.push_back(val);
      }
      if (vals.size() != params.size())
        refuse("generic lambda " + name + " at line " + std::to_string(line_of(out, k)) + " takes " +
               std::to_string(params.size()) + " arguments, its call gives " + std::to_string(vals.size()));
      calls.push_back({k, close + 1, vals});
      k = close;
    }
    if (calls.empty())
      refuse("generic lambda " + name + " is never called with a literal value, so its instances are not known");

    // The body without its braces, with the parameter substituted for one value.
    auto instance = [&](const std::vector<std::string> &vs) {
      std::string inner = sl(out, body_open + 1, body_close);
      std::string r;
      for (size_t i = 0; i < inner.size();) {
        bool hit = false;
        for (size_t k = 0; k < params.size() && !hit; k++) {
          const std::string &pn = params[k];
          std::string dec = "decltype(" + pn + ")::value";
          if (inner.compare(i, dec.size(), dec) == 0) {
            r += vs[k];
            i += dec.size();
            hit = true;
          } else if (inner.compare(i, pn.size(), pn) == 0 && (i == 0 || !ident_c((unsigned char)inner[i - 1])) &&
                     (i + pn.size() >= inner.size() || !ident_c((unsigned char)inner[i + pn.size()]))) {
            // A bare use is the constant itself: the literal in any constant expression (`concat_non_cont<T, dim>`).
            // A use as an object (called, or a member accessed) is not a constant, so it is refused by name.
            size_t after = i + pn.size();
            while (after < inner.size() && (inner[after] == ' ' || inner[after] == '\t')) after += 1;
            if (after < inner.size() && (inner[after] == '(' || inner[after] == '.'))
              refuse("generic lambda " + name + " uses its parameter " + pn + " as an object (call or member), not a constant");
            r += vs[k];
            i += pn.size();
            hit = true;
          }
        }
        if (hit) continue;
        r.push_back(inner[i]);
        i += 1;
      }
      return "{" + r + "}";
    };

    // One sorted list of edits: each call becomes its instance, the definition is removed.
    struct Edit {
      long start, end;
      std::string repl;
    };
    std::vector<Edit> edits;
    for (const auto &c : calls) edits.push_back({c.start, c.end, instance(c.values)});
    edits.push_back({def_start, def_end, ""});
    std::sort(edits.begin(), edits.end(), [](const Edit &a, const Edit &b) { return a.start < b.start; });
    std::string res;
    long pos = 0;
    for (const auto &e : edits) {
      res += sl(out, pos, e.start);
      res += e.repl;
      pos = e.end;
    }
    res += sl(out, pos, n);
    out = res;
  }
  return out;
}

// A kernel parameter whose name is only a comment (`int64_t /*ne10*/,`, concat.cu) is named by it, so the kernel's wrapper
// can pass it on. Only a comment after a type word and before `,` or `)` counts; it becomes its identifier. Other
// comments, and comments in literals, are left alone.
std::string name_commented_params(const std::string &s) {
  static const char *const types[] = {"int", "int64_t", "uint64_t", "int32_t", "uint32_t", "int16_t", "uint16_t", "int8_t",
                                      "uint8_t", "size_t", "float", "double", "unsigned", "long", "short", "bool", "char",
                                      "half"};
  std::string out;
  long i = 0;
  long n = (long)s.size();
  while (i < n) {
    if (s.compare((size_t)i, 2, "/*") == 0) {
      long e = (long)s.find("*/", (size_t)i + 2);
      if (e >= 0) {
        std::string inner = s.substr((size_t)i + 2, (size_t)(e - i - 2));
        bool ident = !inner.empty() && !(inner[0] >= '0' && inner[0] <= '9');
        for (char c : inner)
          if (!ident_c((unsigned char)c)) ident = false;
        // The word before the comment (in out, skipping spaces) and the character after it (skipping spaces).
        long w = (long)out.size();
        while (w > 0 && (out[(size_t)w - 1] == ' ' || out[(size_t)w - 1] == '\t' || out[(size_t)w - 1] == '\n')) w -= 1;
        long ws = w;
        while (ws > 0 && ident_c((unsigned char)out[(size_t)ws - 1])) ws -= 1;
        std::string prev = out.substr((size_t)ws, (size_t)(w - ws));
        long k = e + 2;
        while (k < n && (s[(size_t)k] == ' ' || s[(size_t)k] == '\t' || s[(size_t)k] == '\n')) k += 1;
        bool type_before = false;
        for (const char *t : types)
          if (prev == t) type_before = true;
        bool param_end = k < n && (s[(size_t)k] == ',' || s[(size_t)k] == ')');
        if (ident && type_before && param_end) {
          out += " " + inner;
          i = e + 2;
          continue;
        }
      }
    }
    long lit = skip_literal(s, i);
    if (lit >= 0) {
      out += s.substr((size_t)i, (size_t)(lit - i));
      i = lit;
      continue;
    }
    out.push_back(s[(size_t)i]);
    i += 1;
  }
  return out;
}

// ---- kernel name obfuscation (--obfuscate=SEED; Ruby: kernel_names_of, rename_words, rename_identifiers,
// obfuscate_kernels). Each __global__ name becomes __nfcxx_kn_<FNV-1a 64 of SEED, NUL, name>.

// The names of the __global__ functions in text: the identifier before the first ( of each declaration.
std::vector<std::string> kernel_names_of(const std::string &text) {
  std::vector<std::string> names;
  std::string blanked = blank_comments(text);
  long i = 0;
  long n = (long)blanked.size();
  while (i < n) {
    long e = skip_literal(blanked, i);
    if (e >= 0) {
      i = e;
      continue;
    }
    if (blanked.compare((size_t)i, 10, "__global__") == 0 && !(i > 0 && ident_c(ch(blanked, i - 1))) &&
        !ident_c(ch(blanked, i + 10))) {
      long open_at = str_index(blanked, "(", i + 10);
      if (open_at >= 0) {
        long j = open_at;
        while (j > 0 && !ident_c(ch(blanked, j - 1))) j -= 1;
        long k = j;
        while (k > 0 && ident_c(ch(blanked, k - 1))) k -= 1;
        if (j > k) names.push_back(blanked.substr((size_t)k, (size_t)(j - k)));
      }
      i += 10;
      continue;
    }
    i += 1;
  }
  return names;
}

// s with each whole identifier that is a key of map replaced by its value (no literal or comment handling).
std::string rename_words(const std::string &s, const std::map<std::string, std::string> &map) {
  std::string out;
  long i = 0;
  long n = (long)s.size();
  while (i < n) {
    if (ident_c(ch(s, i)) && !(i > 0 && ident_c(ch(s, i - 1)))) {
      long j = i;
      while (j < n && ident_c(ch(s, j))) j += 1;
      std::string w = s.substr((size_t)i, (size_t)(j - i));
      auto it = map.find(w);
      out += it == map.end() ? w : it->second;
      i = j;
    } else {
      out += s[(size_t)i];
      i += 1;
    }
  }
  return out;
}

// text with each whole identifier that is a key of map replaced. String and character literals and #include lines are
// kept; comments are renamed too.
std::string rename_identifiers(const std::string &text, const std::map<std::string, std::string> &map) {
  std::string out;
  long i = 0;
  long n = (long)text.size();
  while (i < n) {
    if (ch(text, i) == '/' && (ch(text, i + 1) == '/' || ch(text, i + 1) == '*')) {
      long e = skip_literal(text, i);
      out += rename_words(text.substr((size_t)i, (size_t)(e - i)), map);
      i = e;
      continue;
    }
    long e = skip_literal(text, i);
    if (e >= 0) {
      out += text.substr((size_t)i, (size_t)(e - i));
      i = e;
      continue;
    }
    if (text.compare((size_t)i, 8, "#include") == 0) {
      long nl = str_index(text, "\n", i);
      long end = nl < 0 ? n : nl;
      out += text.substr((size_t)i, (size_t)(end - i));
      i = end;
      continue;
    }
    if (ident_c(ch(text, i)) && !(i > 0 && ident_c(ch(text, i - 1)))) {
      long j = i;
      while (j < n && ident_c(ch(text, j))) j += 1;
      std::string w = text.substr((size_t)i, (size_t)(j - i));
      auto it = map.find(w);
      out += it == map.end() ? w : it->second;
      i = j;
      continue;
    }
    out += text[(size_t)i];
    i += 1;
  }
  return out;
}

std::string obfuscate_kernels(const std::string &text, const std::string &seed) {
  std::map<std::string, std::string> map;
  for (const auto &k : kernel_names_of(text)) {
    uint64_t h = 0xcbf29ce484222325ULL;
    std::string in = seed + std::string(1, '\0') + k;
    for (unsigned char b : in) h = (h ^ b) * 0x100000001b3ULL;
    char hex[32];
    std::snprintf(hex, sizeof hex, "%016llx", (unsigned long long)h);
    map[k] = std::string("__nfcxx_kn_") + hex;
  }
  return rename_identifiers(text, map);
}

// A table macro of a carried header (ggml-common.h: GGML_TABLE_BEGIN(type, name, size) opens `static const __device__ type
// name[size] = {`, GGML_TABLE_END() closes it). The device unit would see the macro invocation, not the table, so the
// table is dropped. Here each one-line invocation of such a macro (a body that ends in `{`, or `};`) is replaced by its
// body, with the arguments in place of the parameters. Other macros (GGML_TENSOR_BINARY_OP_LOCALS) are left as they are.
// The lines of text, each with its newline (the last one may have none).
std::vector<std::string> lines_with_newlines(const std::string &text) {
  std::vector<std::string> out;
  size_t b = 0;
  while (b < text.size()) {
    size_t e = text.find('\n', b);
    e = e == std::string::npos ? text.size() : e + 1;
    out.push_back(text.substr(b, e - b));
    b = e;
  }
  return out;
}

std::string expand_table_macros(const std::string &text) {
  std::map<std::string, std::pair<std::vector<std::string>, std::string>> macros;
  for (const auto &line : lines_with_newlines(text)) {
    std::string s = strip(line);
    if (s.compare(0, 7, "#define") != 0) continue;
    std::string r = strip(s.substr(7));
    long lp = str_index(r, "(", 0);
    if (lp <= 0) continue;
    std::string name = strip(sl(r, 0, lp));
    if (name.empty() || !ident_c((unsigned char)name[0]) || name.find(' ') != std::string::npos) continue;
    long rp = matching_paren(r, lp);
    if (rp < 0) continue;
    std::string body = strip(sl(r, rp + 1, (long)r.size()));
    if (!((!body.empty() && body.back() == '{') || body == "};")) continue;
    std::vector<std::string> params;
    for (const auto &q : split_top(sl(r, lp + 1, rp))) params.push_back(strip(q));
    if (params.size() == 1 && params[0].empty()) params.clear();
    macros[name] = {params, body};
  }
  if (macros.empty()) return text;
  // An integer #define (NGRID_IQ1S) is its value in the table's size: the device pass keeps a table whose size is a literal.
  std::map<std::string, std::string> ints;
  for (const auto &line : lines_with_newlines(text)) {
    std::string s = strip(line);
    if (s.compare(0, 7, "#define") != 0) continue;
    std::string r = strip(s.substr(7));
    long sp = 0;
    while (sp < (long)r.size() && ident_c((unsigned char)r[(size_t)sp])) sp += 1;
    if (sp == 0 || sp >= (long)r.size() || r[(size_t)sp] != ' ') continue;
    std::string v = strip(sl(r, sp, (long)r.size()));
    bool digits = !v.empty();
    for (char c : v)
      if (c < '0' || c > '9') digits = false;
    if (digits) ints[sl(r, 0, sp)] = v;
  }
  std::string out;
  for (const auto &line : lines_with_newlines(text)) {
    if (!line.empty() && strip(line)[0] == '#') {
      out += line;
      continue;
    }
    std::string res;
    long i = 0, n = (long)line.size();
    while (i < n) {
      if (!ident_c((unsigned char)line[(size_t)i]) || (i > 0 && ident_c((unsigned char)line[(size_t)i - 1]))) {
        res += line[(size_t)i];
        i += 1;
        continue;
      }
      long j = i;
      while (j < n && ident_c((unsigned char)line[(size_t)j])) j += 1;
      std::string name = sl(line, i, j);
      auto it = macros.find(name);
      long lp = j;
      while (lp < n && white_c(line[(size_t)lp])) lp += 1;
      if (it == macros.end() || lp >= n || line[(size_t)lp] != '(') {
        res += name;
        i = j;
        continue;
      }
      long rp = matching_paren(line, lp);
      if (rp < 0) {
        res += name;
        i = j;
        continue;
      }
      std::vector<std::string> args;
      for (const auto &a : split_top(sl(line, lp + 1, rp))) {
        std::string arg = strip(a);
        if (ints.count(arg)) arg = ints[arg];
        args.push_back(arg);
      }
      if (args.size() == 1 && args[0].empty()) args.clear();
      const auto &params = it->second.first;
      if (args.size() != params.size()) refuse("table macro " + name + " takes " + std::to_string(params.size()) + " arguments");
      const std::string &body = it->second.second;
      for (long k = 0; k < (long)body.size();) {
        if (!ident_c((unsigned char)body[(size_t)k]) || (k > 0 && ident_c((unsigned char)body[(size_t)k - 1]))) {
          res += body[(size_t)k];
          k += 1;
          continue;
        }
        long e = k;
        while (e < (long)body.size() && ident_c((unsigned char)body[(size_t)e])) e += 1;
        std::string w = sl(body, k, e);
        bool sub = false;
        for (size_t q = 0; q < params.size(); q++)
          if (params[q] == w) {
            res += args[q];
            sub = true;
            break;
          }
        if (!sub) res += w;
        k = e;
      }
      // The table is constant data (its qualifier, which the device unit defines as empty, is dropped): a device
      // variable is refused, and a const table is what device code reads as a value.
      for (size_t at = res.find("__device__"); at != std::string::npos; at = res.find("__device__", at))
        res.erase(at, std::string("__device__").size());
      i = rp + 1;
    }
    out += res;
  }
  return out;
}

// ---- HIP source (--hip, docs/notes/gpu.md "CUDA source to HIP") ---------------------------------------------------
// The output is the file itself, with the CUDA names it uses renamed to HIP's: headers, and the runtime's identifiers
// (cudaMalloc -> hipMalloc, cudaError_t -> hipError_t, cudaMemcpyHostToDevice -> hipMemcpyHostToDevice, ...). Kernels,
// __device__ functions, threadIdx and the <<<grid, block>>> launch are HIP's own, so they are kept. Local quoted
// includes are inlined, as in the host copy. Strings and comments are copied as they are.

// The names whose HIP spelling is not "hip" + the CUDA name without "cuda".
const std::map<std::string, std::string> &hip_name_exceptions() {
  static const std::map<std::string, std::string> m = {
      {"cudaDeviceProp", "hipDeviceProp_t"},
      {"cudaDeviceAttr", "hipDeviceAttribute_t"},
      {"cudaPointerAttributes", "hipPointerAttribute_t"},
      {"cudaFuncCache", "hipFuncCache_t"},
  };
  return m;
}

// One line of the file: an include of a CUDA header becomes its HIP header (cuda_runtime.h and the like are one HIP
// header); device_launch_parameters.h is dropped (HIP's runtime header declares what it did); other CUDA headers and
// the NVIDIA-only libraries are refused.
std::string hip_include_line(const std::string &line) {
  std::string s = lstrip_str(line);
  if (s.empty() || s[0] != '#') return line;
  std::string rest = lstrip_str(s.substr(1));
  if (rest.compare(0, 7, "include") != 0) return line;
  std::string q = lstrip_str(rest.substr(7));
  if (q.size() < 2 || (q[0] != '<' && q[0] != '"')) return line;
  size_t e = q.find(q[0] == '<' ? '>' : '"', 1);
  if (e == std::string::npos) return line;
  std::string name = q.substr(1, e - 1);
  if (name == "cuda_runtime.h" || name == "cuda_runtime_api.h" || name == "cuda.h") return "#include <hip/hip_runtime.h>";
  if (name == "cuda_fp16.h") return "#include <hip/hip_fp16.h>";
  if (name == "cuda_bf16.h") return "#include <hip/hip_bf16.h>";
  if (name == "device_launch_parameters.h") return "";
  static const char *const nvidia_only[] = {"cub/", "cooperative_groups", "mma.h", "cuda/", "thrust/", "nv", "cublas",
                                            "cufft", "curand", "cudnn", "cusparse", "cusolver", "cuda"};
  for (const char *p : nvidia_only)
    if (name.compare(0, std::strlen(p), p) == 0) refuse("#include <" + name + ">: no HIP equivalent in the --hip output");
  return line;
}

// One identifier of the file (w, followed by text[j..]): the HIP name, or w.
std::string hip_identifier(const std::string &w, const std::string &text, size_t j) {
  if (w == "__CUDA_ARCH__") refuse("__CUDA_ARCH__: hipcc does not define it (the device branch would silently change)");
  if (w.compare(0, 6, "__cuda") == 0) refuse("internal CUDA name " + w);
  if (w == "cuda" && text.compare(j, 2, "::") == 0) refuse("cuda:: (libcu++) has no HIP equivalent");
  if (w.size() <= 4 || w.compare(0, 4, "cuda") != 0 || !(w[4] >= 'A' && w[4] <= 'Z')) return w;
  auto it = hip_name_exceptions().find(w);
  if (it != hip_name_exceptions().end()) return it->second;
  return "hip" + w.substr(4);
}

std::string hip_source(const std::string &text) {
  // The include lines, line by line.
  std::string lines;
  size_t start = 0;
  while (start <= text.size()) {
    size_t nl = text.find('\n', start);
    std::string line = text.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
    std::string mapped = hip_include_line(line);
    if (!(mapped.empty() && !line.empty())) lines += mapped;
    if (nl == std::string::npos) break;
    lines += "\n";
    start = nl + 1;
  }
  // The identifiers, outside literals and comments.
  std::string out;
  size_t i = 0, n = lines.size();
  while (i < n) {
    long e = skip_literal(lines, (long)i);
    if (e >= 0) {
      out += lines.substr(i, (size_t)e - i);
      i = (size_t)e;
      continue;
    }
    unsigned char c = (unsigned char)lines[i];
    if (ident_c(c)) {
      size_t j = i;
      while (j < n && ident_c((unsigned char)lines[j])) j++;
      std::string w = lines.substr(i, j - i);
      // A number (1.5f, 0x1p3) is copied whole: its letters are not identifiers.
      out += (c >= '0' && c <= '9') ? w : hip_identifier(w, lines, j);
      i = j;
      continue;
    }
    out += (char)c;
    i++;
  }
  return out;
}

// Does the text call cudaLaunchKernel (as a whole identifier)?
bool calls_cuda_launch_kernel(const std::string &text) {
  const std::string w = "cudaLaunchKernel";
  for (size_t p = text.find(w); p != std::string::npos; p = text.find(w, p + 1))
    if ((p == 0 || !ident_c((unsigned char)text[p - 1])) &&
        (p + w.size() >= text.size() || !ident_c((unsigned char)text[p + w.size()])))
      return true;
  return false;
}

// The HIP shims of the CUDA names HIP lacks (lib/hip/nfcxx_hip_shims.h). The rewriter is build/cuda-rewrite under the
// repository root, so the header is found from the executable's location; the output copies it, so it stands alone.
std::string hip_shims_text() {
  std::error_code ec;
#ifdef __APPLE__
  std::filesystem::path self = std::filesystem::canonical(self_path(), ec);
#else
  std::filesystem::path self = std::filesystem::read_symlink(self_path(), ec);
#endif
  if (ec) return "";
  std::filesystem::path h = self.parent_path().parent_path() / "lib" / "hip" / "nfcxx_hip_shims.h";
  std::string text;
  if (!read_file(h.string(), text)) {
    std::fprintf(stderr, "cuda-rewrite: warning: no HIP shims at %s\n", h.string().c_str());
    return "";
  }
  return text;
}

int emit_hip(const std::string &text, const std::string &path) {
  g_hip_mode = true;
  std::map<std::string, bool> seen;
  std::string expanded = expand_includes(text, dirname_of(path), 0, seen);
  std::string out = "// Generated by cuda-rewrite --hip (nfcxx) from " + path + "; hipcc compiles it as HIP source.\n";
  // nvcc includes the runtime for every .cu file; hipcc needs its header for __global__, threadIdx and the launch.
  out += "#include <hip/hip_runtime.h>\n";
  out += hip_shims_text();
  // CUDA's cudaLaunchKernel takes a typed kernel pointer (its C++ API); HIP's takes const void*. This overload is the
  // conversion, so the call in the source needs no change.
  if (calls_cuda_launch_kernel(expanded))
    out += "template <typename F>\n"
           "inline hipError_t hipLaunchKernel(F *f, dim3 g, dim3 b, void **args, size_t shmem, hipStream_t s) {\n"
           "  return hipLaunchKernel((const void *)f, g, b, args, shmem, s);\n"
           "}\n";
  out += hip_source(expanded);
  std::fwrite(out.data(), 1, out.size(), stdout);
  return 0;
}

// --host-instances: every launch must be plain (`f<<<...>>>(...)`, f a function or a pointer), which the front end
// takes. A launch that names a kernel template needs a wrapper per instance from the text, so it is refused.
void refuse_template_launches(const std::string &text) {
  const std::map<long, long> dirs = directive_ends(text);
  for (long i = 0; i < (long)text.size();) {
    auto d = dirs.find(i);
    if (d != dirs.end() && d->second > i) { i = d->second; continue; }
    long e = skip_literal(text, i);
    if (e >= 0) { i = e; continue; }
    if (sl_n(text, i, 3) != "<<<") { i++; continue; }
    long j = i - 1;
    while (j >= 0 && white_c(ch(text, j))) j -= 1;
    long b = j + 1;
    while (b > 0 && ident_c(ch(text, b - 1))) b -= 1;
    KernelTemplate kt;
    if (ch(text, j) == '>' || kernel_template(sl(text, b, j + 1), kt)) refuse(g_host_instances_why);
    i += 3;
  }
}

int main(int argc, char **argv) {
  bool device = false;
  bool hip = false;
  bool has_kernels = false;
  std::string kernels_path;
  bool has_obfuscate = false;
  std::string obfuscate_seed;
  bool has_path = false;
  std::string path;
  for (int a = 1; a < argc; a++) {
    std::string arg = argv[a];
    if (arg.compare(0, 2, "-I") == 0) {
      g_incdirs.push_back(arg.substr(2));
    } else if (arg.compare(0, 2, "-D") == 0) {
      g_user_defines.push_back(arg.substr(2));
    } else if (arg.compare(0, 2, "-U") == 0) {
      g_user_undefs.push_back(arg.substr(2));
    } else if (arg == "--device") {
      device = true;
      g_device_mode = true;
    } else if (arg == "--hip") {
      hip = true;
    } else if (arg == "--exports") {
      g_exports = true;
    } else if (arg == "--edg-launches") {
      g_edg_launches = true;
    } else if (arg.compare(0, 10, "--kernels=") == 0) {
      has_kernels = true;
      kernels_path = arg.substr(10);
    } else if (arg.compare(0, 15, "--host-symbols=") == 0) {
      std::string syms;
      if (!read_file(arg.substr(15), syms)) {
        std::fprintf(stderr, "cuda-rewrite: cannot read %s\n", arg.substr(15).c_str());
        return 1;
      }
      g_host_symbols = ruby_split_nl(syms);
    } else if (arg.compare(0, 17, "--host-instances=") == 0) {
      g_host_instances = true;
      g_host_instances_why = arg.substr(17);
    } else if (arg.compare(0, 12, "--obfuscate=") == 0) {
      has_obfuscate = true;
      obfuscate_seed = arg.substr(12);
    } else if (!has_path) {
      has_path = true;
      path = arg;
    } else {
      return usage();
    }
  }
  if (!has_path) return usage();
  std::string text;
  if (!read_file(path, text)) {
    std::fprintf(stderr, "cuda-rewrite: cannot read %s\n", path.c_str());
    return 1;
  }
  if (hip) return emit_hip(text, path);
  if (device) text = blank_comments(name_commented_params(text));
  text = dynamic_shared_rewrite(strip_launch_bounds(text));
  std::map<std::string, bool> seen;
  g_expanded = expand_includes(text, dirname_of(path), 0, seen);
  if (word_in(g_expanded, "ExclusiveScan") && g_expanded.find("__nfcxx_cub_scan_op_fold") == std::string::npos) {
    // cub::DeviceScan::ExclusiveScan: once more, with the kernels of cub/device/device_scan_op.cuh
    g_scan_op_wanted = true;
    seen.clear();
    g_expanded = expand_includes(text, dirname_of(path), 0, seen);
  }
  if (device) g_expanded = expand_table_macros(expand_qualifier_macros(g_expanded));
  g_expanded = expand_declaration_macros(g_expanded);
  g_expanded = split_choice_launches(g_expanded);
  if (g_host_instances) {
    refuse_template_launches(g_expanded);
  } else {
    if (g_edg_launches || device) g_retry_argv = argv;
    g_expanded = inline_generic_lambdas(g_expanded);
    g_expanded = launch_prepare(g_expanded);
  }
  if (has_obfuscate) g_expanded = obfuscate_kernels(g_expanded, obfuscate_seed);
  std::string result;
  if (device) {
    // The device unit is built from the conditionals of the device pass (see resolve_conditionals).
    Defs defs;
    // The driver's -D options first (the host compile has them, so the device pass must too), then -U, then the
    // device pass's own macros, which win.
    for (const auto &d : g_user_defines) {
      size_t eq = d.find('=');
      std::string name = eq == std::string::npos ? d : d.substr(0, eq);
      if (name.empty()) refuse("-D with no macro name");
      if (name.find('(') != std::string::npos) refuse("-D " + name + ": a function-like macro is not carried into the device unit");
      Def df;
      df.text = eq == std::string::npos ? std::string("1") : d.substr(eq + 1);
      defs[name] = df;
    }
    for (const auto &u : g_user_undefs) defs.erase(u);
    for (const auto &kv : DEVICE_PASS_MACROS) {
      Def df;
      df.text = kv.first == "__CUDA_ARCH__" ? std::to_string(device_cuda_arch()) : kv.second;
      defs[kv.first] = df;
    }
    g_expanded = resolve_conditionals(g_expanded, defs);
    // #include lines of system headers are not in the device unit (a top-level piece may carry one in front of a
    // declaration, so they are removed here, not by the piece's keep decision).
    std::string joined;
    bool first = true;
    for (const auto &l : ruby_split_nl(g_expanded)) {
      std::string ls = lstrip_str(l);
      std::string after_hash = lstrip_str(ls.size() >= 1 ? ls.substr(1) : std::string());
      bool drop = ls.compare(0, 8, "#include") == 0 || (!ls.empty() && ls[0] == '#' && after_hash.compare(0, 7, "include") == 0);
      if (drop) continue;
      if (!first) joined += "\n";
      joined += l;
      first = false;
    }
    g_expanded = joined;
    auto dk = device_tu(g_expanded);
    // The refusal looks at the device unit, not the file: a CUB call in a host helper the unit drops is not a problem.
    refuse_unlowered_cccl(dk.first);
    if (has_kernels) {
      FILE *kf = std::fopen(kernels_path.c_str(), "wb");
      if (kf) {
        for (const auto &k : dk.second) std::fprintf(kf, "%s\n", k.c_str());
        std::fclose(kf);
      }
      // the address table: one "host expression<TAB>wrapper" line per address-taken instance (empty if none)
      std::string af = kernels_path + ".addr";
      FILE *af_file = std::fopen(af.c_str(), "wb");
      if (af_file) {
        std::set<std::string> seen_host;
        for (const auto &p : g_addr_table)
          if (seen_host.insert(p.first).second) std::fprintf(af_file, "%s\t%s\n", p.first.c_str(), p.second.c_str());
        std::fclose(af_file);
      }
      if (!g_device_vars.empty()) {
        if (FILE *vf = std::fopen((kernels_path + ".vars").c_str(), "wb")) {
          for (const auto &v : g_device_vars) std::fprintf(vf, "%s\n", v.c_str());
          std::fclose(vf);
        }
      }
      // the kernel templates whose instances the text does not give (one name per line, empty if none)
      FILE *uf = std::fopen((kernels_path + ".unresolved").c_str(), "wb");
      if (uf) {
        for (const auto &u : g_unresolved) std::fprintf(uf, "%s\n", u.c_str());
        std::fclose(uf);
      }
    }
    result = dk.first;
  } else {
    // The host copy has the local headers expanded too: their launches are in the host unit as well.
    result = host_linkage(drop_device_bodies(rewrite(g_expanded, path)));
  }
  std::fwrite(result.data(), 1, result.size(), stdout);
  return 0;
}
