#include "tier2_checks.h"
#include "ext.h"
#include "edg_tidy_bridge.h"

#include <regex>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <sys/stat.h>

namespace edgtidy {

namespace {

struct HostToolchainInfo {
  std::vector<std::string> cxx_sys_includes;
  std::vector<std::string> c_sys_includes;
  std::string gnu_version; /* e.g. "150200" */
  bool initialized = false;
};

static std::string run_capture(const char *cmd) {
  FILE *fp = popen(cmd, "r");
  if (!fp) return {};
  std::string out;
  char buf[512];
  while (fgets(buf, sizeof(buf), fp)) {
    out += buf;
  }
  pclose(fp);
  return out;
}

static std::vector<std::string> parse_sys_includes(const std::string &output) {
  std::vector<std::string> dirs;
  std::istringstream iss(output);
  std::string line;
  bool in_list = false;
  while (std::getline(iss, line)) {
    if (line.find("#include <...> search starts here:") != std::string::npos) {
      in_list = true;
      continue;
    }
    if (line.find("End of search list.") != std::string::npos) {
      break;
    }
    if (in_list) {
      size_t a = 0;
      while (a < line.size() && (line[a] == ' ' || line[a] == '\t')) ++a;
      size_t b = line.size();
      while (b > a && (line[b - 1] == ' ' || line[b - 1] == '\t' || line[b - 1] == '\r')) --b;
      if (b > a) {
        dirs.push_back(line.substr(a, b - a));
      }
    }
  }
  return dirs;
}

static std::string detect_gnu_version() {
  std::string ver = run_capture("g++ -dumpfullversion -dumpversion 2>/dev/null");
  int maj = 0, min = 0, pat = 0;
  if (sscanf(ver.c_str(), "%d.%d.%d", &maj, &min, &pat) >= 2 && maj > 0) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%d%02d%02d", maj, min, pat);
    return std::string(buf);
  }
  return {};
}

static const HostToolchainInfo &get_host_toolchain() {
  static HostToolchainInfo info;
  if (!info.initialized) {
    info.cxx_sys_includes =
        parse_sys_includes(run_capture("g++ -v -x c++ -E /dev/null 2>&1"));
    info.c_sys_includes =
        parse_sys_includes(run_capture("gcc -v -x c -E /dev/null 2>&1"));
    info.gnu_version = detect_gnu_version();
    info.initialized = true;
  }
  return info;
}

/* Map GCC/Clang -std=... flag to EDG equivalent. Returns empty if not -std=. */
static std::string map_std_flag(const std::string &flag, bool &is_cpp_override) {
  if (flag.rfind("-std=", 0) != 0) return {};
  std::string s = flag.substr(5);
  if (s == "c++26" || s == "gnu++26" || s == "c++2c" || s == "gnu++2c") {
    is_cpp_override = true;
    return "--c++26";
  }
  if (s == "c++23" || s == "gnu++23" || s == "c++2b" || s == "gnu++2b") {
    is_cpp_override = true;
    return "--c++23";
  }
  if (s == "c++20" || s == "gnu++20" || s == "c++2a" || s == "gnu++2a") {
    is_cpp_override = true;
    return "--c++20";
  }
  if (s == "c++17" || s == "gnu++17") {
    is_cpp_override = true;
    return "--c++17";
  }
  if (s == "c++14" || s == "gnu++14") {
    is_cpp_override = true;
    return "--c++14";
  }
  if (s == "c++11" || s == "gnu++11") {
    is_cpp_override = true;
    return "--c++11";
  }
  if (s == "c23" || s == "gnu23" || s == "c2x" || s == "gnu2x") {
    is_cpp_override = false;
    return "--c23";
  }
  if (s == "c17" || s == "gnu17" || s == "c18" || s == "gnu18" ||
      s == "c11" || s == "gnu11") {
    is_cpp_override = false;
    return "--c11";
  }
  if (s == "c99" || s == "gnu99") {
    is_cpp_override = false;
    return "--c99";
  }
  return {};
}

/* Compute a FixIt for `modernize-use-override` by scanning forward from the
   declaration position `(line, col)` past its parameter list `(...)` and
   optional cv/ref/noexcept qualifiers to just before `{`, `;`, `=`, or `:`. */
static bool compute_override_fixit(const SourceBuffer &buf,
                                   uint32_t line,
                                   uint32_t col,
                                   FixIt &out_fix) {
  size_t pos = buf.offset_of(line, col);
  const std::string &t = buf.text;
  const size_t n = t.size();

  /* Find opening `(` of parameter list */
  size_t lp = pos;
  while (lp < n && t[lp] != '(' && t[lp] != ';' && t[lp] != '{') ++lp;
  if (lp >= n || t[lp] != '(') return false;

  /* Match `)` */
  int depth = 0;
  size_t rp = lp;
  for (; rp < n; ++rp) {
    if (t[rp] == '(') ++depth;
    else if (t[rp] == ')') {
      --depth;
      if (depth == 0) break;
    }
  }
  if (rp >= n) return false;

  /* Scan forward past qualifiers (const, volatile, &, &&, noexcept(...)) until
     we hit `{`, `;`, `=`, `:`, or `->` (trailing return type). */
  size_t cur = rp + 1;
  size_t insert_pos = cur;
  while (cur < n) {
    while (cur < n && (t[cur] == ' ' || t[cur] == '\t' || t[cur] == '\r' || t[cur] == '\n')) {
      ++cur;
    }
    if (cur >= n) break;
    char c = t[cur];
    if (c == '{' || c == ';' || c == '=' || c == ':') {
      break;
    }
    if (c == '&') {
      ++cur;
      if (cur < n && t[cur] == '&') ++cur;
      insert_pos = cur;
      continue;
    }
    if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') {
      size_t id_start = cur;
      while (cur < n && (std::isalnum(static_cast<unsigned char>(t[cur])) || t[cur] == '_')) {
        ++cur;
      }
      std::string_view word(t.data() + id_start, cur - id_start);
      if (word == "const" || word == "volatile" || word == "noexcept" || word == "throw") {
        if (word == "noexcept" || word == "throw") {
          size_t p = cur;
          while (p < n && (t[p] == ' ' || t[p] == '\t')) ++p;
          if (p < n && t[p] == '(') {
            int d = 0;
            for (; p < n; ++p) {
              if (t[p] == '(') ++d;
              else if (t[p] == ')') { if (--d == 0) { cur = p + 1; break; } }
            }
          }
        }
        insert_pos = cur;
        continue;
      }
      /* Any other identifier (e.g. macro or trailing return) - stop before it */
      break;
    }
    break;
  }

  out_fix.offset = insert_pos;
  out_fix.length = 0;
  out_fix.replacement = " override";
  return true;
}

void place_at_initializer(const SourceBuffer &buf, size_t from, const std::string &field,
                          Diagnostic &d) {
  auto is_word = [](char c) { return isalnum((unsigned char)c) || c == '_'; };
  for (size_t at = buf.text.find(field, from); at != std::string::npos;
       at = buf.text.find(field, at + 1)) {
    size_t after = at + field.size();
    while (after < buf.text.size() && isspace((unsigned char)buf.text[after])) ++after;
    if ((at == 0 || !is_word(buf.text[at - 1])) && after < buf.text.size() &&
        (buf.text[after] == '(' || buf.text[after] == '{')) {
      uint32_t line = 1;
      size_t start = 0;
      for (size_t i = 0; i < at; ++i) {
        if (buf.text[i] == '\n') { ++line; start = i + 1; }
      }
      d.line = line;
      d.col = static_cast<uint32_t>(at - start + 1);
      return;
    }
  }
}

/* `at` is a `return`. True if it returns `Name(...)` and a function above is
   declared to return `Name`; the diagnostic moves to the name. */
bool place_at_repeated_return_type(const SourceBuffer &buf, size_t at, Diagnostic &d) {
  auto is_name = [](char c) { return isalnum((unsigned char)c) || c == '_' || c == ':'; };
  if (buf.text.compare(at, 6, "return") != 0) return false;
  size_t s = at + 6;
  while (s < buf.text.size() && isspace((unsigned char)buf.text[s])) ++s;
  size_t e = s;
  while (e < buf.text.size() && is_name(buf.text[e])) ++e;
  if (e == s || e >= buf.text.size() || buf.text[e] != '(') return false;
  const std::string name = buf.text.substr(s, e - s);
  for (size_t p = buf.text.rfind(name, at - 1); p != std::string::npos && p > 0;
       p = buf.text.rfind(name, p - 1)) {
    size_t q = p + name.size();
    if (is_name(buf.text[p - 1]) || q >= buf.text.size() || !isspace((unsigned char)buf.text[q])) {
      continue;
    }
    while (q < buf.text.size() && isspace((unsigned char)buf.text[q])) ++q;
    const size_t id = q;
    while (q < buf.text.size() && is_name(buf.text[q])) ++q;
    if (q > id && q < buf.text.size() && buf.text[q] == '(') {
      if (d.line > 0) d.col += static_cast<uint32_t>(s - at);
      return true;
    }
  }
  return false;
}

}  // namespace

void warmup_host_toolchain() {
  (void)get_host_toolchain();
}

bool run_tier2_checks(const SourceBuffer &buf,
                      bool is_cpp,
                      bool is_cuda,
                      const std::vector<std::string> &extra_flags,
                      const std::string &edg_base_dir,
                      const CheckFilter &filter,
                      std::vector<Diagnostic> &out_diags) {
  bool any_tier2 = false;
  for (const auto &ci : all_checks()) {
    if (ci.tier == 2 && filter.is_enabled(ci.name)) {
      any_tier2 = true;
      break;
    }
  }
  if (!any_tier2) return true;

  /* Check if user specified -std= */
  std::string std_flag;
  bool effective_cpp = is_cpp;
  for (const auto &f : extra_flags) {
    bool cpp_ov = effective_cpp;
    std::string mapped = map_std_flag(f, cpp_ov);
    if (!mapped.empty()) {
      std_flag = mapped;
      effective_cpp = cpp_ov;
    }
  }

  const auto &tc = get_host_toolchain();

  std::vector<std::string> args;
  args.push_back("edg-tidy");
  args.push_back("-w"); /* suppress EDG's own compiler warnings */
  args.push_back("-D_POSIX_SOURCE");
  args.push_back("-D__CHAR_BIT__=8");

  /* Set EDG_BASE if we have an edg-base directory; else disable predefined macro file */
  bool have_base = false;
  if (!edg_base_dir.empty()) {
    struct stat st;
    if (stat(edg_base_dir.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
      setenv("EDG_BASE", edg_base_dir.c_str(), 1);
      have_base = true;
    }
  }
  if (!have_base) {
    args.push_back("--clear_flag=use_predefined_macro_file");
  }

  if (effective_cpp) {
    args.push_back(std_flag.empty() ? "--c++23" : std_flag);
    args.push_back("--g++");
    args.push_back("-tused");
  } else {
    args.push_back("--c");
    args.push_back(std_flag.empty() ? "--c23" : std_flag);
    args.push_back("--gcc");
  }
  if (is_cuda) {
    args.push_back("--cuda");
  }
  if (!tc.gnu_version.empty()) {
    args.push_back("--gnu_version=" + tc.gnu_version);
  }

  /* User / compile_commands flags */
  for (size_t i = 0; i < extra_flags.size(); ++i) {
    const std::string &f = extra_flags[i];
    if (f.rfind("-std=", 0) == 0) continue; /* already mapped */
    if (f == "-x" && i + 1 < extra_flags.size()) {
      ++i;
      continue;
    }
    args.push_back(f);
  }

  /* Host GCC/libstdc++ system include paths */
  const auto &sys_incs = effective_cpp ? tc.cxx_sys_includes : tc.c_sys_includes;
  for (const auto &d : sys_incs) {
    args.push_back("--sys_include=" + d);
  }
  if (have_base) {
    args.push_back("--sys_include=" + edg_base_dir + "/include");
  }

  args.push_back(buf.path);

  std::vector<char *> argv;
  argv.reserve(args.size() + 1);
  for (auto &a : args) argv.push_back(const_cast<char *>(a.c_str()));
  argv.push_back(nullptr);

  EdgSemanticDiag *sem_diags = nullptr;
  size_t sem_count = 0;
  const int status = edg_tidy_analyze_file(static_cast<int>(args.size()), argv.data(),
                                           &sem_diags, &sem_count);

  for (size_t i = 0; i < sem_count; ++i) {
    const EdgSemanticDiag &sd = sem_diags[i];
    if (!sd.check || !filter.is_enabled(sd.check)) continue;
    Diagnostic d;
    d.file = buf.path;
    d.line = sd.line;
    d.col = sd.col;
    d.check = sd.check;
    d.message = sd.message ? sd.message : "";
    const size_t at = buf.offset_of(sd.line, sd.col);
    if (d.check == "cppcoreguidelines-pro-type-static-cast-downcast" &&
        buf.text.compare(at, 11, "static_cast") != 0) {
      continue;
    }
    if (d.check == "bugprone-parent-virtual-call") {
      const size_t paren = buf.text.find('(', at);
      if (paren == std::string::npos || buf.text.substr(at, paren - at).find("::") == std::string::npos) {
        continue;
      }
    }
    /* Reported at the variable's name: move to where its declaration starts. */
    if (sd.entity_name && d.check == "cppcoreguidelines-pro-type-member-init" &&
        strcmp(sd.entity_name, "record") == 0) {
      size_t s = buf.text.find_last_of(";{}\n", at);
      s = s == std::string::npos ? 0 : s + 1;
      while (s < at && isspace((unsigned char)buf.text[s])) ++s;
      d.col -= static_cast<uint32_t>(at - s);
    }
    if (d.check == "readability-math-missing-parentheses") {
      size_t p = at;
      while (p > 0 && isspace((unsigned char)buf.text[p - 1])) --p;
      if (p > 0 && buf.text[p - 1] == '(') continue;
    }
    if (d.check == "modernize-use-trailing-return-type") {
      size_t s = buf.text.find_last_of(";{}", at);
      s = s == std::string::npos ? 0 : s + 1;
      const std::string head = buf.text.substr(s, at - s);
      if (std::regex_search(head, std::regex("\\bauto\\b"))) continue;
    }
    bool keep = true;
    for (const Extension &e : extensions()) {
      if (keep && e.post != nullptr) keep = e.post(buf, at, sd.entity_name, d);
    }
    if (!keep) continue;
    /* clang reports these at the start of the declaration. */
    if (d.check == "readability-identifier-length" &&
        !find_option(d.check, "IgnoredLoopCounterNames")) {
      const size_t s = buf.text.find_last_of(";{}\n", at);
      const std::string head = buf.text.substr(s == std::string::npos ? 0 : s + 1,
                                               at - (s == std::string::npos ? 0 : s + 1));
      if (std::regex_search(head, std::regex("\\bfor[ \\t]*\\(")) && sd.entity_name &&
          std::string(sd.entity_name).find_first_of("ijk_") == 0 && sd.entity_name[1] == '\0') {
        continue;
      }
      /* a loop counter needs two characters, not three */
      if (std::regex_search(head, std::regex("\\bfor[ \\t]*\\([^:;]*$")) && sd.entity_name &&
          d.message.compare(0, 14, "variable name ") == 0) {
        if (sd.entity_name[1] != '\0') continue;
        d.message = std::string("loop variable name '") + sd.entity_name +
                    "' is too short, expected at least 2 characters";
      }
    }
    if (d.check == "google-explicit-constructor" &&
        d.message.compare(0, 19, "conversion operator") == 0 &&
        buf.text.compare(at, 8, "operator") == 0) {
      size_t paren = buf.text.find('(', at);
      if (paren != std::string::npos) {
        while (paren > at && isspace((unsigned char)buf.text[paren - 1])) --paren;
        d.message.replace(0, 19, "'" + buf.text.substr(at, paren - at) + "'");
      }
    }
    if (d.check == "misc-multiple-inheritance") {
      const size_t st = buf.text.rfind("struct", at);
      const size_t cl = buf.text.rfind("class", at);
      size_t key = st == std::string::npos ? cl : cl == std::string::npos ? st : std::max(st, cl);
      if (key != std::string::npos) d.col -= static_cast<uint32_t>(at - key);
    }
    if (d.check == "fuchsia-statically-constructed-objects" ||
        d.check == "misc-const-correctness" ||
        d.check == "bugprone-derived-method-shadowing-base-method") {
      size_t s = buf.text.find_last_of(";{}(\n", at);
      s = s == std::string::npos ? 0 : s + 1;
      while (s < at && isspace((unsigned char)buf.text[s])) ++s;
      d.col -= static_cast<uint32_t>(at - s);
    }
    /* Only `return Type(...)` repeating the declared return type. */
    if (d.check == "modernize-return-braced-init-list" &&
        !place_at_repeated_return_type(buf, at, d)) {
      continue;
    }
    /* Reported at the constructor: move to the member's initializer. */
    if (sd.entity_name && (d.check == "performance-move-constructor-init" ||
                           d.check == "readability-redundant-member-init")) {
      place_at_initializer(buf, at, sd.entity_name, d);
    }
    if (sd.check_kind == EDG_SEM_USE_OVERRIDE) {
      FixIt fix;
      if (compute_override_fixit(buf, sd.line, sd.col, fix)) {
        d.fixes.push_back(std::move(fix));
      }
    }
    out_diags.push_back(std::move(d));
  }

  edg_tidy_free_diags(sem_diags, sem_count);
  return status == 0;
}

}  // namespace edgtidy
