// The Ninja generator: build.ninja in the top binary directory, from the targets, custom commands and properties the
// configure made (State::generate_ninja, nfcast_cmake.hpp). See docs/notes/nfcast-cmake.md, "Generating build files".
//
// Each source file of a target is one compile edge, each target with objects one link (or archive) edge, and each custom
// command one CUSTOM_COMMAND edge. The compile and link flags come from the target's own properties and from the usage
// requirements of the targets it links (INTERFACE_* properties, followed through INTERFACE_LINK_LIBRARIES), the build type
// and the language standard; generator expressions are evaluated for the configuration and the language of the edge.
#if defined(__unix__) || defined(__APPLE__)
#include <sys/stat.h>
#endif

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string_view>
#include <vector>

#include "nfcast_cmake_impl.hpp"

namespace nfcast {
namespace cmake {
namespace {

// The value of a Ninja variable: only "$" needs escaping.
std::string value_escape(const std::string& s) {
  std::string o;
  for (char c : s) {
    if (c == '$') o += "$$";
    else o += c;
  }
  return o;
}

// A path or name in a build statement: "$", " " and ":" are escaped.
std::string path_escape(const std::string& s) {
  std::string o;
  for (char c : s) {
    if (c == '$') o += "$$";
    else if (c == ' ') o += "$ ";
    else if (c == ':') o += "$:";
    else o += c;
  }
  return o;
}

// One word for /bin/sh: quoted unless it is made of safe characters. As CMake does, the shell operators given as
// whole words (">", ">>", "<", "|", "&&") go to the shell as they are.
std::string shell_word(const std::string& s) {
  if (s == ">" || s == ">>" || s == "<" || s == "|" || s == "&&") return s;
  if (s.empty()) return "''";
  bool safe = true;
  for (char c : s)
    if (!(std::isalnum(static_cast<unsigned char>(c)) || std::strchr("_./=:+,@%-", c))) safe = false;
  if (safe) return s;
  std::string o = "'";
  for (char c : s) {
    if (c == '\'') o += "'\\''";
    else o += c;
  }
  return o + "'";
}

// The last part of a path.
std::string basename_of(const std::string& p) {
  std::size_t s = p.find_last_of('/');
  return s == std::string::npos ? p : p.substr(s + 1);
}

// The path of p relative to base (both absolute, normalized); p itself when they share no root.
std::string relpath(const std::string& base, const std::string& p) {
  auto parts = [](const std::string& s) {  // the non-empty '/'-separated names of s
    std::vector<std::string_view> v;
    for (std::size_t k = 0; k <= s.size();) {
      std::size_t e = s.find('/', k);
      if (e == std::string::npos) e = s.size();
      if (e > k) v.emplace_back(s.data() + k, e - k);
      k = e + 1;
    }
    return v;
  };
  std::vector<std::string_view> b = parts(base), q = parts(p);
  std::size_t n = 0;
  while (n < b.size() && n < q.size() && b[n] == q[n]) ++n;
  if (n == 0) return p;
  std::string o;
  for (std::size_t i = n; i < b.size(); ++i) o += o.empty() ? ".." : "/..";
  for (std::size_t i = n; i < q.size(); ++i) {
    if (!o.empty()) o += '/';
    o += q[i];
  }
  return o.empty() ? "." : o;
}

std::vector<std::string> split(const std::string& s) {  // a list: ';' outside generator expressions
  std::vector<std::string> out;
  std::string cur;
  int depth = 0;
  for (std::size_t i = 0; i < s.size(); ++i) {
    if (s.compare(i, 2, "$<") == 0) {
      ++depth;
      cur += "$<";
      ++i;
      continue;
    }
    if (s[i] == '>' && depth > 0) --depth;
    if (s[i] == ';' && depth == 0) {
      if (!cur.empty()) out.push_back(cur);
      cur.clear();
      continue;
    }
    cur += s[i];
  }
  if (!cur.empty()) out.push_back(cur);
  return out;
}

// " | implicit... || order-only..." (either part may be empty).
std::string deps_text(const std::vector<std::string>& implicit, const std::vector<std::string>& order_only) {
  std::string o;
  if (!implicit.empty()) {
    o += " |";
    for (const std::string& i : implicit) o += " " + path_escape(i);
  }
  if (!order_only.empty()) {
    o += " ||";
    for (const std::string& d : order_only) o += " " + path_escape(d);
  }
  return o;
}

bool truthy(const std::string& v) {
  std::string u;
  for (char c : v) u += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  if (u.empty() || u == "0" || u == "OFF" || u == "NO" || u == "FALSE" || u == "N" || u == "IGNORE") return false;
  return u.size() < 9 || u.compare(u.size() - 9, 9, "-NOTFOUND") != 0;
}

std::string upper(std::string s) {
  for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return s;
}

std::string lang_of(const std::string& path) {
  std::size_t dot = path.rfind('.');
  if (dot == std::string::npos) return "";
  std::string ext = path.substr(dot);
  if (ext == ".c") return "C";
  if (ext == ".cc" || ext == ".cpp" || ext == ".cxx" || ext == ".C" || ext == ".c++" || ext == ".cp") return "CXX";
  if (ext == ".s" || ext == ".S" || ext == ".asm") return "ASM";
  return "";
}

// An object file given as a source: linked as it is (CMake's external objects), not compiled.
bool is_object(const std::string& path) {
  std::size_t dot = path.rfind('.');
  return dot != std::string::npos && (path.compare(dot, std::string::npos, ".o") == 0 || path.compare(dot, std::string::npos, ".obj") == 0);
}

class Ninja {
 public:
  explicit Ninja(Impl& I) : I_(I) {}

  // The export files (absolute path, text) that generate_ninja writes next to build.ninja.
  std::vector<std::pair<std::string, std::string>> files;

  bool run(std::string& text, std::string& error) {
    top_src_ = I_.top_dir->source;
    top_bin_ = I_.top_dir->binary;
    config_ = topvar("CMAKE_BUILD_TYPE").value_or("");
    cxx_ = topvar("CMAKE_CXX_COMPILER").value_or("c++");
    cc_ = topvar("CMAKE_C_COMPILER").value_or("cc");
    try {
      for (Target* tg : I_.target_order) target(tg);
      for (const auto& d : I_.dirs) dir_custom(d.get());
      install_rules();
      test_files();
      if (!compile_commands_.empty()) {
        std::string json = "[\n";
        for (std::size_t i = 0; i < compile_commands_.size(); ++i) json += (i ? ",\n" : "") + compile_commands_[i];
        files.push_back({top_bin_ + "/compile_commands.json", json + "\n]\n"});
      }
      all_and_default();
    } catch (const std::string& e) {
      error = e;
      return false;
    }
    std::string head;
    head += "# CMAKE generated file: DO NOT EDIT!\n# Generated by nfcast-cmake \"Ninja\" generator.\n\n";
    head += "ninja_required_version = 1.5\n\n";
    head += rules_;
    text = head + body_;
    return true;
  }

 private:
  Impl& I_;
  std::string top_src_, top_bin_, config_, cxx_, cc_;
  std::string body_, rules_;
  std::set<std::string> rule_names_;
  std::map<const Dir*, std::vector<std::string>> all_;  // what each directory's "all" builds (its own targets)
  void all_add(const Dir* d, const std::string& what) { all_[d].push_back(what); }

  [[noreturn]] void fail(const std::string& msg) { throw msg; }

  std::optional<std::string> topvar(const std::string& name) { return I_.get(*I_.top, name); }

  // A variable as its directory left it: CMake builds a directory's targets with the value at the end of the directory.
  std::optional<std::string> dirvar(const Dir* d, const std::string& name) { return I_.get(*d->scope, name); }

  std::string prop(const Target* tg, const std::string& name) const {
    auto it = tg->props.find(name);
    return it == tg->props.end() ? std::string() : it->second;
  }

  void rule(const std::string& name, const std::string& body) {
    if (rule_names_.insert(name).second) rules_ += "rule " + name + "\n" + body + "\n";
  }

  std::string rel(const std::string& abs) const { return relpath(top_bin_, abs); }

  // ---- the output of a target ----
  std::string output_dir(const Target* tg, const char* prop, const char* var) {
    std::string d = prop_or(tg, prop);
    if (d.empty()) d = topvar(var).value_or("");
    return d.empty() ? tg->dir->binary : I_.abs_path(tg->dir->binary, d);
  }
  std::string prop_or(const Target* tg, const char* name) const {
    auto it = tg->props.find(name);
    return it == tg->props.end() ? std::string() : it->second;
  }

  // The file a target builds ("" for none: object, interface and utility targets, which are phony).
  std::string output(const Target* tg) {
    if (!tg->alias_of.empty()) {
      Target* real = I_.find_target(tg->alias_of);
      return real ? output(real) : std::string();
    }
    if (tg->imported) {
      const std::string loc = imported_location(*tg, config_);
      return loc.empty() ? std::string() : I_.abs_path(tg->dir->binary, loc);
    }
    const std::string& ty = tg->type;
    std::string name = prop_or(tg, "OUTPUT_NAME");
    if (ty == "STATIC_LIBRARY" && !prop_or(tg, "ARCHIVE_OUTPUT_NAME").empty()) name = prop_or(tg, "ARCHIVE_OUTPUT_NAME");
    if ((ty == "SHARED_LIBRARY" || ty == "MODULE_LIBRARY") && !prop_or(tg, "LIBRARY_OUTPUT_NAME").empty()) name = prop_or(tg, "LIBRARY_OUTPUT_NAME");
    if (name.empty()) name = tg->name;
    if (ty == "EXECUTABLE") {
      std::string dir = output_dir(tg, "RUNTIME_OUTPUT_DIRECTORY", "CMAKE_RUNTIME_OUTPUT_DIRECTORY");
      std::string suffix = prop_or(tg, "SUFFIX");  // the target's SUFFIX, else the toolchain's (Emscripten: .js)
      if (suffix.empty()) suffix = topvar("CMAKE_EXECUTABLE_SUFFIX").value_or("");
      return dir + "/" + name + suffix;
    }
    if (ty == "STATIC_LIBRARY") {
      std::string dir = output_dir(tg, "ARCHIVE_OUTPUT_DIRECTORY", "CMAKE_ARCHIVE_OUTPUT_DIRECTORY");
      std::string pre = prop_or(tg, "PREFIX");
      return dir + "/" + (pre.empty() ? "lib" : pre) + name + (prop_or(tg, "SUFFIX").empty() ? ".a" : prop_or(tg, "SUFFIX"));
    }
    if (ty == "SHARED_LIBRARY" || ty == "MODULE_LIBRARY") {
      std::string dir = output_dir(tg, "LIBRARY_OUTPUT_DIRECTORY", "CMAKE_LIBRARY_OUTPUT_DIRECTORY");
      std::string pre = prop_or(tg, "PREFIX");
      return dir + "/" + (pre.empty() ? "lib" : pre) + name + (prop_or(tg, "SUFFIX").empty() ? ".so" : prop_or(tg, "SUFFIX"));
    }
    return std::string();
  }

  // A shared library's names: the soname, and the file that is linked. With VERSION or SOVERSION the file and the soname
  // carry them, and output() (the name the dependents link) is a link to the soname, which is a link to the file.
  struct SoNames {
    std::string real, soname;  // paths
  };
  SoNames so_names(const Target* tg) {
    const std::string link = output(tg);
    const std::string v = prop_or(tg, "VERSION"), so = prop_or(tg, "SOVERSION");
    if (tg->type != "SHARED_LIBRARY" || (v.empty() && so.empty())) return {link, link};
    return {link + "." + (v.empty() ? so : v), link + "." + (so.empty() ? v : so)};
  }

  // ---- generator expressions ----
  // Evaluates the expressions of s for a target (tg may be null), the language, and whether this is a link line.
  int nesting_ = 0;
  std::string nested(const std::string& s, const Target* tg, const std::string& lang, bool link) {
    if (nesting_ > 32) fail("Self reference in generator expression: \"" + s + "\".");
    ++nesting_;
    std::string r = genex(s, tg, lang, link);
    --nesting_;
    return r;
  }
  std::string genex(const std::string& s, const Target* tg, const std::string& lang, bool link) {
    if (s.find("$<") == std::string::npos) return s;  // most values have no expression
    std::string out;
    for (std::size_t i = 0; i < s.size();) {
      if (s.compare(i, 2, "$<") == 0) {
        std::size_t j = match(s, i);
        out += one(s.substr(i + 2, j - i - 2), tg, lang, link);
        i = j + 1;
      } else {
        out += s[i++];
      }
    }
    return out;
  }

  // The index of the '>' that closes the '<' at lt.
  static std::size_t match(const std::string& s, std::size_t lt) {
    int depth = 0;
    for (std::size_t k = lt; k < s.size(); ++k) {
      if (s.compare(k, 2, "$<") == 0) {
        ++depth;
        ++k;
      } else if (s[k] == '>') {
        if (--depth == 0) return k;
      }
    }
    throw std::string("unterminated generator expression in \"" + s + "\"");
  }

  // The arguments of a genex, split at its top-level commas.
  static std::vector<std::string> args(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    int depth = 0;
    for (std::size_t i = 0; i < s.size(); ++i) {
      if (s.compare(i, 2, "$<") == 0) {
        ++depth;
        cur += "$<";
        ++i;
        continue;
      }
      if (s[i] == '>' && depth > 0) --depth;
      if (s[i] == ',' && depth == 0) {
        out.push_back(cur);
        cur.clear();
        continue;
      }
      cur += s[i];
    }
    out.push_back(cur);
    return out;
  }

  std::string one(const std::string& inner, const Target* tg, const std::string& lang, bool link) {
    if (inner.compare(0, 2, "$<") == 0) {  // $<COND:value>
      std::size_t k = match(inner, 0);
      if (k + 1 >= inner.size() || inner[k + 1] != ':') throw std::string("bad conditional generator expression");
      bool on = truthy(genex(inner.substr(0, k + 1), tg, lang, link));
      return on ? genex(inner.substr(k + 2), tg, lang, link) : std::string();
    }
    std::size_t colon = inner.find(':');
    std::string name = colon == std::string::npos ? inner : inner.substr(0, colon);
    std::string arg = colon == std::string::npos ? std::string() : inner.substr(colon + 1);
    if (name == "CONFIG") {
      if (arg.empty()) return config_;
      return upper(arg) == upper(config_) ? "1" : "0";
    }
    if (name == "COMPILE_LANGUAGE" || name == "COMPILE_LANG_AND_ID") {
      std::vector<std::string> p = args(arg);
      if (name == "COMPILE_LANGUAGE") return std::any_of(p.begin(), p.end(), [&](const std::string& x) { return upper(x) == lang; }) ? "1" : "0";
      if (p.size() < 2 || upper(p[0]) != lang) return "0";
      const std::string id = topvar("CMAKE_" + lang + "_COMPILER_ID").value_or("");
      return std::find(p.begin() + 1, p.end(), id) != p.end() ? "1" : "0";
    }
    if (name == "TARGET_OBJECTS") {
      Target* x = linked(arg);
      if (!x) fail("No target \"" + arg + "\" for generator expression $<" + name + ">.");
      std::string out;
      for (const std::string& o : object_files(x)) out += (out.empty() ? "" : ";") + o;
      return out;
    }
    if (name == "TARGET_FILE_BASE_NAME") {
      Target* x = I_.find_target(arg);
      if (!x) fail("No target \"" + arg + "\" for generator expression $<" + name + ">.");
      const std::string out_name = prop_or(x, "OUTPUT_NAME");
      return out_name.empty() ? x->name : out_name;
    }
    if (name == "PLATFORM_ID") return upper(arg) == upper(topvar("CMAKE_SYSTEM_NAME").value_or("")) ? "1" : "0";
    if (name == "BOOL") return truthy(genex(arg, tg, lang, link)) ? "1" : "0";
    if (name == "STREQUAL" || name == "EQUAL" || name.compare(0, 8, "VERSION_") == 0 || name == "IN_LIST" || name == "IF") {
      std::vector<std::string> p = args(arg);
      if (p.size() != (name == "IF" ? 3u : 2u)) fail("$<" + name + "> takes " + (name == "IF" ? "three" : "two") + " parameters: \"" + inner + "\"");
      if (name == "IF") return genex(p[truthy(genex(p[0], tg, lang, link)) ? 1 : 2], tg, lang, link);
      std::string l = genex(p[0], tg, lang, link), r = genex(p[1], tg, lang, link);
      if (name == "STREQUAL") return l == r ? "1" : "0";
      if (name == "EQUAL") return number(l) == number(r) ? "1" : "0";
      if (name == "IN_LIST") {
        for (const std::string& e : State::split_list(r, true))
          if (e == l) return "1";
        return "0";
      }
      int c = compare_versions(l, r);
      bool on = name == "VERSION_LESS" ? c < 0 : name == "VERSION_GREATER" ? c > 0 : name == "VERSION_EQUAL" ? c == 0
                : name == "VERSION_LESS_EQUAL" ? c <= 0 : name == "VERSION_GREATER_EQUAL" ? c >= 0
                : (fail("Unsupported generator expression $<" + name + ":...>"), false);
      return on ? "1" : "0";
    }
    if (name == "C_COMPILER_ID" || name == "CXX_COMPILER_ID" || name == "C_COMPILER_VERSION" || name == "CXX_COMPILER_VERSION") {
      if (arg.empty()) return topvar("CMAKE_" + name).value_or("");
    }
    if (name == "NOT") return truthy(genex(arg, tg, lang, link)) ? "0" : "1";
    if (name == "AND" || name == "OR") {
      bool and_ = name == "AND";
      bool acc = and_;
      for (const std::string& a : args(arg)) {
        bool v = truthy(genex(a, tg, lang, link));
        acc = and_ ? (acc && v) : (acc || v);
      }
      return acc ? "1" : "0";
    }
    if (name == "BUILD_INTERFACE") return genex(arg, tg, lang, link);
    if (name == "INSTALL_INTERFACE") return std::string();
    if (name == "LINK_ONLY") return link ? genex(arg, tg, lang, link) : std::string();
    if (name == "COMMA") return ",";
    if (name == "SEMICOLON") return ";";
    if (name == "ANGLE-R") return ">";
    if (name == "TARGET_FILE" || name == "TARGET_LINKER_FILE" || name == "TARGET_FILE_DIR" || name == "TARGET_FILE_NAME") {
      Target* x = I_.find_target(arg);
      if (!x) fail("No target \"" + arg + "\" for generator expression $<" + name + ">.");
      std::string f = output(x);
      if (f.empty()) fail("Target \"" + arg + "\" has no file for $<" + name + ">.");
      if (name == "TARGET_FILE_DIR") return f.substr(0, f.rfind('/'));
      if (name == "TARGET_FILE_NAME") return f.substr(f.rfind('/') + 1);
      return f;
    }
    if (name.size() > 12 && name.compare(name.size() - 12, 12, "_COMPILER_ID") == 0) {  // $<CXX_COMPILER_ID:GNU,Clang>
      std::string lang_name = name.substr(0, name.size() - 12);
      std::string id = upper(topvar("CMAKE_" + lang_name + "_COMPILER_ID").value_or(""));
      if (lang_name != "C" && lang_name != "CXX") fail("Unsupported generator expression $<" + name + ":...> in \"" + inner + "\" (nfcast-cmake generates Ninja build files).");
      std::size_t from = 0;
      while (from <= arg.size()) {  // a comma-separated list of ids
        std::size_t comma = arg.find(',', from);
        std::string one_id = upper(arg.substr(from, comma == std::string::npos ? std::string::npos : comma - from));
        if (one_id == id) return "1";
        if (comma == std::string::npos) break;
        from = comma + 1;
      }
      return "0";
    }
    if (name == "TARGET_PROPERTY") {  // $<TARGET_PROPERTY:tgt,prop>: the target's property (empty when unset)
      std::size_t comma = arg.find(',');
      // (a value may hold expressions of its own, which are evaluated for the target it belongs to)
      if (comma == std::string::npos) return tg ? nested(prop_or(tg, arg.c_str()), tg, lang, link) : std::string();
      std::string tn = arg.substr(0, comma), prop = arg.substr(comma + 1);
      Target* x = I_.find_target(tn);
      if (!x) fail("No target \"" + tn + "\" for generator expression $<TARGET_PROPERTY:...>.");
      return nested(prop_or(x, prop.c_str()), x, lang, link);
    }
    fail("Unsupported generator expression $<" + name + ":...> in \"" + inner + "\" (nfcast-cmake generates Ninja build files).");
  }

  // A value list with generator expressions evaluated, one entry per list item.
  std::vector<std::string> values(const std::string& list, const Target* tg, const std::string& lang, bool link) {
    std::vector<std::string> out;
    for (const std::string& item : split(list)) {
      for (std::string& v : split(genex(item, tg, lang, link)))
        if (!v.empty()) out.push_back(std::move(v));
    }
    return out;
  }

  // ---- usage requirements ----
  // The target a link item names; an ALIAS stands for its target, which has the properties.
  Target* linked(const std::string& name) {
    Target* x = I_.find_target(name);
    return x && !x->alias_of.empty() ? I_.find_target(x->alias_of) : x;
  }
  // The targets a target uses: its direct link libraries, and through their INTERFACE_LINK_LIBRARIES, the ones they publish.
  void usage_targets(const Target* tg, std::vector<const Target*>& out) {
    for (const std::string& e : split(prop_or(tg, "LINK_LIBRARIES"))) {
      Target* x = linked(genex(e, tg, "", false));
      if (!x) continue;
      if (std::find(out.begin(), out.end(), x) != out.end()) continue;
      out.push_back(x);
      interface_closure(x, out);
    }
  }
  void interface_closure(const Target* x, std::vector<const Target*>& out) {
    for (const std::string& e : split(prop_or(x, "INTERFACE_LINK_LIBRARIES"))) {
      Target* y = linked(genex(e, x, "", true));
      if (!y || std::find(out.begin(), out.end(), y) != out.end()) continue;
      out.push_back(y);
      interface_closure(y, out);
    }
  }

  // ---- link line ----
  // The libraries a link line names, in order: a target's file, an imported location, or -l for a system library.
  void link_items(const Target* tg, std::vector<std::string>& items, std::vector<std::string>& implicit, bool* static_cxx = nullptr) {
    std::set<std::string> seen;
    std::function<void(const Target*, bool)> walk = [&](const Target* x, bool direct) {
      std::string list = direct ? prop_or(x, "LINK_LIBRARIES") : prop_or(x, "INTERFACE_LINK_LIBRARIES");
      std::vector<std::string> named;  // one item may stand for several ($<TARGET_OBJECTS:x>)
      for (const std::string& e : split(list))
        for (std::string& v : split(genex(e, x, "", true))) named.push_back(std::move(v));
      for (const std::string& v : named) {
        if (v.empty() || v == "debug" || v == "optimized" || v == "general") continue;
        // an object file of this build has to be built before the link
        if (v.size() > 2 && v.compare(v.size() - 2, 2, ".o") == 0 && v.compare(0, top_bin_.size() + 1, top_bin_ + "/") == 0 && !seen.count(v))
          implicit.push_back(rel(v));
        Target* y = linked(v);
        // an object library linked directly: its objects, ahead of the libraries they use
        if (y && y->type == "OBJECT_LIBRARY" && direct) {
          std::size_t at = 0;
          for (const std::string& o : object_files(y))
            if (seen.insert(o).second) {
              items.insert(items.begin() + static_cast<std::ptrdiff_t>(at++), o);
              implicit.push_back(rel(o));
            }
        }
        if (y && y->type != "UTILITY" && y->type != "OBJECT_LIBRARY" && y->type != "INTERFACE_LIBRARY") {
          std::string f = output(y);
          if (f.empty() || !seen.insert(f).second) continue;
          items.push_back(f);
          if (static_cxx && !y->imported && y->type == "STATIC_LIBRARY")
            for (const std::string& s : split(prop_or(y, "SOURCES")))
              if (s.compare(0, 2, "$<") != 0 && lang_of(s) == "CXX") *static_cxx = true;
          if (y->type != "EXECUTABLE") implicit.push_back(rel(f));
          walk(y, false);
          continue;
        }
        if (y) {  // an INTERFACE library: its interface links only
          walk(y, false);
          continue;
        }
        if (!seen.insert(v).second) continue;
        if (v[0] == '-' || v.find('/') != std::string::npos || v.find('.') != std::string::npos) items.push_back(v);
        else items.push_back("-l" + v);
      }
    };
    walk(tg, true);
  }

  // The link's RPATH as CMake sets it. In the build tree: BUILD_RPATH and the directory of every shared library linked by
  // its path. Installed: INSTALL_RPATH, with those directories outside the project if INSTALL_RPATH_USE_LINK_PATH.
  std::string rpath_flag(const Target* tg, const std::vector<std::string>& items, bool installed) {
    if (truthy(topvar("CMAKE_SKIP_RPATH").value_or(""))) return "";
    auto set = [&](const char* prop, const char* var) {
      const std::string p = prop_or(tg, prop);
      return truthy(p.empty() ? topvar(var).value_or("") : p);
    };
    if (set("BUILD_WITH_INSTALL_RPATH", "CMAKE_BUILD_WITH_INSTALL_RPATH")) installed = true;
    if (installed && truthy(topvar("CMAKE_SKIP_INSTALL_RPATH").value_or(""))) return "";
    if (!installed && set("SKIP_BUILD_RPATH", "CMAKE_SKIP_BUILD_RPATH")) return "";
    std::vector<std::string> dirs;
    auto add = [&](const std::string& d) {
      if (!d.empty() && std::find(dirs.begin(), dirs.end(), d) == dirs.end()) dirs.push_back(d);
    };
    for (const std::string& d : split(prop_or(tg, installed ? "INSTALL_RPATH" : "BUILD_RPATH"))) add(d);
    if (!installed || set("INSTALL_RPATH_USE_LINK_PATH", "CMAKE_INSTALL_RPATH_USE_LINK_PATH")) {
      auto inside = [](const std::string& d, const std::string& top) {
        return d == top || d.compare(0, top.size() + 1, top + "/") == 0;
      };
      for (const std::string& it : items) {
        const std::string name = basename_of(it);
        const std::size_t so = name.find(".so");
        if (it.empty() || it[0] != '/' || so == std::string::npos || (so + 3 != name.size() && name[so + 3] != '.')) continue;
        const std::string d = it.substr(0, it.rfind('/'));
        if (d == "/usr/lib" || d == "/lib" || d == "/usr/lib64" || d == "/lib64" || d.compare(0, 9, "/usr/lib/") == 0) continue;
        if (installed && (inside(d, top_bin_) || inside(d, top_src_))) continue;
        add(d);
      }
    }
    std::string joined;
    for (const std::string& d : dirs) joined += (joined.empty() ? "" : ":") + d;
    return joined.empty() ? "" : " " + shell_word("-Wl,-rpath," + joined);
  }

  // Whether an install() rule installs the target's linked file.
  bool is_installed(const Target* tg) const {
    for (const auto& dp : I_.dirs)
      for (const InstallRule& r : dp->install)
        if (r.kind == "TARGET" && r.item == tg->name && (r.artifact == "RUNTIME" || r.artifact == "LIBRARY")) return true;
    return false;
  }

  // ---- flags of a target for a language ----
  // -std=gnu++17, or -std=c++17 with EXTENSIONS OFF (and -std=gnu11 / c11 for C).
  // The C++ standard the compile features ask for: the largest cxx_std_NN of the target's COMPILE_FEATURES and of the
  // INTERFACE_COMPILE_FEATURES of the targets it uses (0: none), as CMake raises the standard for them.
  int feature_standard(const Target* tg, const std::string& lang) {
    if (lang != "CXX") return 0;
    int best = 0;
    auto scan = [&](const std::string& list) {
      for (const std::string& f : split(list))
        if (f.rfind("cxx_std_", 0) == 0) best = std::max(best, std::atoi(f.c_str() + 8));
    };
    scan(prop_or(tg, "COMPILE_FEATURES"));
    std::vector<const Target*> used;
    usage_targets(tg, used);
    for (const Target* u : used) scan(prop_or(u, "INTERFACE_COMPILE_FEATURES"));
    return best;
  }
  std::string std_flag(const Target* tg, const std::string& lang) {
    std::string std_ = prop_or(tg, (lang + "_STANDARD").c_str());
    if (std_.empty()) std_ = topvar("CMAKE_" + lang + "_STANDARD").value_or("");
    // years in order: 98 and 99 come before 03
    auto rank = [](int y) { return y >= 90 ? y - 100 : y; };
    const int need = feature_standard(tg, lang);
    if (need > 0 && (std_.empty() ? rank(need) > rank(std::atoi(topvar("CMAKE_" + lang + "_STANDARD_DEFAULT").value_or("0").c_str()))
                                  : rank(std::atoi(std_.c_str())) < rank(need)))
      std_ = std::to_string(need);
    std::string ext = prop_or(tg, (lang + "_EXTENSIONS").c_str());
    if (ext.empty()) ext = topvar("CMAKE_" + lang + "_EXTENSIONS").value_or("ON");
    const std::string def = topvar("CMAKE_" + lang + "_STANDARD_DEFAULT").value_or("");
    // before 3.22 (CMP0128 OLD) only a standard that was asked for is named; since then the compiler's own goes unsaid
    const bool cmp0128 = dirvar(tg->dir, "__CMP0128").value_or("") == "NEW";
    if (std_.empty() && (!cmp0128 || truthy(ext))) return "";
    if (std_ == def && truthy(ext) && cmp0128) return "";
    if (std_.empty()) std_ = def;
    if (std_.empty()) return "";
    return std::string("-std=") + (truthy(ext) ? "gnu" : "c") + (lang == "CXX" ? "++" : "") + std_;
  }
  std::string build_type_flags(const Dir* d, const std::string& lang) {
    std::string cfg = upper(config_);
    if (cfg.empty()) return "";
    std::string v = dirvar(d, "CMAKE_" + lang + "_FLAGS_" + cfg).value_or("");
    if (!dirvar(d, "CMAKE_" + lang + "_FLAGS_" + cfg)) {
      if (cfg == "DEBUG") v = "-g";
      else if (cfg == "RELEASE") v = "-O3 -DNDEBUG";
      else if (cfg == "MINSIZEREL") v = "-Os -DNDEBUG";
      else if (cfg == "RELWITHDEBINFO") v = "-O2 -g -DNDEBUG";
    }
    return v;
  }

  // The language a source is compiled as: its LANGUAGE property, else its extension. Assembly is compiled only in a
  // project that enables ASM, as in CMake.
  std::string source_lang(const Target* tg, const std::string& src) {
    auto sp = tg->dir->sources.find(src);
    if (sp != tg->dir->sources.end()) {
      auto l = sp->second.find("LANGUAGE");
      if (l != sp->second.end() && !l->second.empty()) return l->second;
    }
    const std::string sl = lang_of(src);
    return sl == "ASM" && !I_.cache.count("__ASM_ENABLED") ? "" : sl;
  }

  // ---- targets ----
  // The object of a source of a target; "../x.cc" is written as "__/x.cc", as CMake does.
  std::string object_path(const Target* tg, const std::string& src) {
    std::string r = relpath(tg->dir->source, src);
    std::string objrel;
    for (std::size_t i = 0; i < r.size();) {
      if (r.compare(i, 3, "../") == 0) {
        objrel += "__/";
        i += 3;
      } else {
        objrel += r[i++];
      }
    }
    return tg->dir->binary + "/CMakeFiles/" + tg->name + ".dir/" + objrel + ".o";
  }
  // The objects an object library builds.
  std::vector<std::string> object_files(const Target* tg) {
    std::vector<std::string> out;
    std::set<std::string> seen;
    for (const std::string& s : split(prop_or(tg, "SOURCES"))) {
      const std::string src = target_source(tg, genex(s, tg, "", false));
      std::string sl = source_lang(tg, src);
      if (!sl.empty() && seen.insert(src).second) out.push_back(object_path(tg, src));
    }
    return out;
  }
  void target(Target* tg) {
    if (!tg->alias_of.empty() || tg->imported) return;
    if (tg->type == "INTERFACE_LIBRARY" && tg->custom.empty()) return;
    if (tg->type == "UTILITY") return;  // custom targets are written by dir_custom
    std::string file = output(tg);
    std::vector<std::string> order_only;
    for (const std::string& d : split(prop_or(tg, "__DEPENDS"))) order_only.push_back(d);

    // PRE_BUILD steps: before the compiles; PRE_LINK before the link; POST_BUILD after it.
    std::vector<std::string> pre_build, pre_link, post_build;  // stamp files, relative to the build directory
    for (const CustomCmd& c : tg->custom) {
      if (c.when == "PRE_BUILD") pre_build.push_back(rel(stamp_custom(tg, c, "prebuild", {})));
      else if (c.when == "PRE_LINK") pre_link.push_back(rel(stamp_custom(tg, c, "prelink", {})));
      else if (c.when == "POST_BUILD") post_build.push_back(rel(stamp_custom(tg, c, "postbuild", file.empty() ? std::vector<std::string>{} : std::vector<std::string>{rel(file)})));
    }

    std::string tdir = tg->dir->binary + "/CMakeFiles/" + tg->name + ".dir";
    std::vector<std::string> objects;
    bool any_cxx = false;
    std::vector<const Target*> uses;
    usage_targets(tg, uses);
    std::vector<std::string> includes, defines_all, options_all, link_opts;
    std::vector<std::string> src_list;
    std::set<std::string> listed;
    for (const std::string& s : split(prop_or(tg, "SOURCES"))) {
      if (s.compare(0, 2, "$<") == 0 && s.compare(0, 17, "$<TARGET_OBJECTS:") == 0 && s.back() == '>') {
        const Target* from = I_.find_target(genex(s.substr(17, s.size() - 18), tg, "", false));
        if (!from) fail("No target for generator expression \"" + s + "\".");
        for (const std::string& o : object_files(from)) objects.push_back(o);
        continue;
      }
      for (std::string& v : split(genex(s, tg, "", false)))
        if (!v.empty() && listed.insert(target_source(tg, v)).second) src_list.push_back(std::move(v));
    }
    for (const std::string& s : src_list) {
      std::string src = target_source(tg, s);
      std::string sl = source_lang(tg, src);
      if (sl.empty()) continue;  // headers and other files
      if (!is_generated(src) && !exists(src)) fail("Cannot find source file: " + src);
      if (sl == "CXX") any_cxx = true;
    }
    // a generated source that is not compiled (a header) is made before the target's compiles
    for (const std::string& s : src_list) {
      const std::string src = target_source(tg, s);
      if (is_generated(src) && source_lang(tg, src).empty() && !is_object(src)) order_only.push_back(rel(src));
    }
    for (const std::string& s : src_list) {
      std::string src = target_source(tg, s);
      if (is_object(src)) {
        objects.push_back(src);
        continue;
      }
      auto sp = tg->dir->sources.find(src);
      std::string sl = source_lang(tg, src);
      if (sl.empty()) continue;
      std::string obj = object_path(tg, src);
      objects.push_back(obj);
      compile_edge(tg, src, sl, obj, uses, pre_build, order_only, sp == tg->dir->sources.end() ? nullptr : &sp->second);
    }

    if (tg->type == "OBJECT_LIBRARY" || file.empty()) {
      std::string list;
      for (const std::string& o : objects) list += " " + path_escape(rel(o));
      emit_phony(tg->name, list, order_only);
      // an object library is built with "all" though nothing links it
      if (tg->type == "OBJECT_LIBRARY" && !truthy(prop_or(tg, "EXCLUDE_FROM_ALL")))
        for (const std::string& o : objects) all_add(tg->dir, path_escape(rel(o)));
      return;
    }
    // link (or archive) edge
    std::vector<std::string> items, implicit;
    bool static_cxx = false;
    if (tg->type != "STATIC_LIBRARY") link_items(tg, items, implicit, &static_cxx);
    std::string lang = prop_or(tg, "LINKER_LANGUAGE");
    if (lang.empty()) lang = any_cxx || static_cxx ? "CXX" : "C";
    // CMAKE_<LANG>_FLAGS and the configuration's, then CMAKE_<KIND>_LINKER_FLAGS, as CMake links (none for an archive)
    std::string flags;
    auto flag = [&](const std::string& v) {
      if (!v.empty()) flags += (flags.empty() ? "" : " ") + v;
    };
    if (tg->type != "STATIC_LIBRARY") {
      flag(dirvar(tg->dir, "CMAKE_" + lang + "_FLAGS").value_or(""));
      flag(build_type_flags(tg->dir, lang));
      const std::string of = tg->type == "EXECUTABLE"       ? "CMAKE_EXE_LINKER_FLAGS"
                             : tg->type == "MODULE_LIBRARY" ? "CMAKE_MODULE_LINKER_FLAGS"
                                                            : "CMAKE_SHARED_LINKER_FLAGS";
      flag(dirvar(tg->dir, of).value_or(""));
      if (!config_.empty()) flag(dirvar(tg->dir, of + "_" + upper(config_)).value_or(""));
    }
    std::string lf, rpath, installed_rpath;
    if (tg->type != "STATIC_LIBRARY") {
      rpath = rpath_flag(tg, items, false);
      installed_rpath = rpath_flag(tg, items, true);
      lf = rpath;
    }
    for (const Target* u : uses) {
      for (const std::string& o : values(prop_or(u, "INTERFACE_LINK_OPTIONS"), u, lang, true)) lf += " " + o;
    }
    for (const std::string& o : values(prop_or(tg, "LINK_OPTIONS"), tg, lang, true)) lf += " " + o;
    std::string libs;
    for (const std::string& it : items) libs += " " + shell_word(it);
    std::string kind = tg->type == "EXECUTABLE" ? "EXECUTABLE_LINKER" : tg->type == "STATIC_LIBRARY" ? "STATIC_LIBRARY_LINKER" : "SHARED_LIBRARY_LINKER";
    std::string rname = lang + "_" + kind;
    std::string cmd = lang == "CXX" ? cxx_ : cc_;
    if (tg->type == "EXECUTABLE") {
      rule(rname, "  command = " + value_escape(cmd) + " $FLAGS $LINK_FLAGS $in -o $out $LINK_LIBRARIES\n  description = Linking " + lang + " executable $out");
    } else if (tg->type == "STATIC_LIBRARY") {
      // CMAKE_AR and CMAKE_RANLIB (the toolchain's emar and emranlib for Emscripten), else ar and ranlib
      const std::string ar = topvar("CMAKE_AR").value_or("ar"), ranlib = topvar("CMAKE_RANLIB").value_or("ranlib");
      rule(rname, "  command = rm -f $out && " + value_escape(shell_word(ar)) + " qc $out $in && " +
                      value_escape(shell_word(ranlib)) + " $out\n  description = Linking " + lang + " static library $out");
    } else {
      rule(rname, "  command = " + value_escape(cmd) + " $FLAGS -shared $LINK_FLAGS $SONAME $in -o $TARGET_FILE $LINK_LIBRARIES$SYMLINKS\n  description = Linking " + lang + " shared library $TARGET_FILE");
    }
    std::vector<std::string> deps = order_only;
    for (const std::string& p : pre_link) deps.push_back(p);
    std::string in_list;
    for (const std::string& o : objects) in_list += " " + path_escape(rel(o));
    std::string implicit_list = deps_text(implicit, deps);
    std::string fl = flags;
    if (tg->type != "STATIC_LIBRARY" && (tg->type == "SHARED_LIBRARY" || tg->type == "MODULE_LIBRARY")) fl = "-fPIC " + flags;
    if (tg->type == "EXECUTABLE" && truthy(prop_or(tg, "POSITION_INDEPENDENT_CODE"))) fl = "-fPIE " + flags;
    std::string soname_flag, symlinks, target_file = rel(file);
    if (tg->type == "SHARED_LIBRARY" || tg->type == "MODULE_LIBRARY") {
      const SoNames so = so_names(tg);
      target_file = rel(so.real);
      if (tg->type == "SHARED_LIBRARY") soname_flag = shell_word("-Wl,-soname," + basename_of(so.soname));
      std::string links;
      if (so.real != file) {
        if (so.soname != so.real) {
          symlinks += " && ln -sfn " + shell_word(basename_of(so.real)) + " " + shell_word(rel(so.soname));
          if (so.soname != file) links += " " + path_escape(rel(so.soname));
        }
        symlinks += " && ln -sfn " + shell_word(basename_of(so.soname)) + " " + shell_word(rel(file));
        links += " " + path_escape(rel(file));
      }
      body_ += "build " + path_escape(target_file) + (links.empty() ? "" : " |" + links) + ": " + rname + in_list + implicit_list + "\n";
      body_ += "  TARGET_FILE = " + value_escape(shell_word(target_file)) + "\n";
      body_ += "  SONAME = " + value_escape(soname_flag) + "\n";
      body_ += "  SYMLINKS = " + value_escape(symlinks) + "\n";
    } else {
      edge(target_file, rname, in_list, implicit_list);
    }
    body_ += "  FLAGS = " + value_escape(trim(fl)) + "\n";
    body_ += "  LINK_FLAGS = " + value_escape(trim(lf)) + "\n";
    body_ += "  LINK_LIBRARIES = " + value_escape(trim(libs)) + "\n";
    // An installed file with another RPATH than the build tree's is linked again, for install to copy (CMake rewrites the
    // RPATH while installing instead).
    if (installed_rpath != rpath && is_installed(tg)) {
      const std::string real = tg->type == "EXECUTABLE" ? file : so_names(tg).real;
      const std::string again = tg->dir->binary + "/CMakeFiles/CMakeRelink.dir/" + tg->name + "/" + basename_of(real);
      body_ += "build " + path_escape(rel(again)) + ": " + rname + in_list + implicit_list + "\n";
      if (tg->type != "EXECUTABLE") {
        body_ += "  TARGET_FILE = " + value_escape(shell_word(rel(again))) + "\n";
        body_ += "  SONAME = " + value_escape(soname_flag) + "\n";
      }
      body_ += "  FLAGS = " + value_escape(trim(fl)) + "\n";
      body_ += "  LINK_FLAGS = " + value_escape(trim(installed_rpath + lf.substr(rpath.size()))) + "\n";
      body_ += "  LINK_LIBRARIES = " + value_escape(trim(libs)) + "\n";
      relinked_[tg] = again;
      // part of "all", since --install copies what the build made and builds nothing
      if (!truthy(prop_or(tg, "EXCLUDE_FROM_ALL"))) all_add(tg->dir, path_escape(rel(again)));
    }
    // the target's name, then "all"
    if (rel(file) != tg->name) emit_phony(tg->name, " " + path_escape(rel(file)), {});  // the file is its own name
    // the POST_BUILD stamps run after the link, and "all" builds them with it
    if (!truthy(prop_or(tg, "EXCLUDE_FROM_ALL"))) {  // else built only as what another target needs
      for (const std::string& p : post_build) all_add(tg->dir, path_escape(p));
      all_add(tg->dir, path_escape(rel(file)));
    }
  }

  static std::string trim(const std::string& s) {
    std::size_t a = s.find_first_not_of(' ');
    if (a == std::string::npos) return "";
    std::size_t b = s.find_last_not_of(' ');
    return s.substr(a, b - a + 1);
  }

  bool exists(const std::string& p) const {
    std::ifstream f(p);
    return static_cast<bool>(f);
  }

  // A file some custom command outputs (it need not exist yet).
  bool is_generated(const std::string& p) const {
    if (!outputs_) {
      outputs_.emplace();
      for (const auto& d : I_.dirs)
        for (const CustomCmd& c : d->custom)
          for (const std::string& o : c.outputs) outputs_->insert(I_.abs_path(d->binary, o));
    }
    return outputs_->count(p) != 0;
  }
  mutable std::optional<std::set<std::string>> outputs_;

  // The file a target's source names. A relative name that a custom command generates is that output (in the build
  // directory), even when the source tree has a file of the same name, as in CMake.
  std::string target_source(const Target* tg, const std::string& s) const {
    if (!s.empty() && s[0] != '/') {
      const std::string b = I_.source_path(tg->dir->binary, s);
      if (is_generated(b)) return b;
    }
    return I_.source_path(tg->dir->source, s);
  }

  // A DEPENDS name of a custom command or target: the output of a custom command in the binary directory when there is
  // one, else the file in the source directory.
  std::string dep_path(const Dir* d, const std::string& x) const {
    if (!x.empty() && x[0] != '/') {
      const std::string b = I_.abs_path(d->binary, x);
      if (is_generated(b)) return b;
    }
    return I_.abs_path(d->source, x);
  }

  void edge(const std::string& out, const std::string& rule_name, const std::string& inputs, const std::string& implicit) {
    body_ += "build " + path_escape(out) + ": " + rule_name + inputs + implicit + "\n";
  }

  void emit_phony(const std::string& name, const std::string& inputs, const std::vector<std::string>& order_only) {
    std::string deps = inputs;
    if (!order_only.empty()) {
      deps += " ||";
      for (const std::string& d : order_only) deps += " " + path_escape(d);
    }
    body_ += "build " + path_escape(name) + ": phony" + deps + "\n";
  }

  std::vector<std::string> compile_commands_;  // compile_commands.json's entries (EXPORT_COMPILE_COMMANDS)
  static std::string json_string(const std::string& s) {
    std::string out = "\"";
    for (unsigned char c : s) {
      if (c == '"' || c == '\\') out += '\\', out += static_cast<char>(c);
      else if (c == '\n') out += "\\n";
      else if (c == '\t') out += "\\t";
      else if (c < 0x20) {
        char buf[8];
        std::snprintf(buf, sizeof buf, "\\u%04x", c);
        out += buf;
      } else out += static_cast<char>(c);
    }
    return out + "\"";
  }
  std::map<const Target*, std::string> relinked_;  // the file install copies, where it is not the build tree's
  std::set<std::string> pch_written_;
  std::set<std::string> joined_;  // the generated sources named both ways

  // One compile edge. The flags are the target's, the source's and the usage requirements of what the target links.
  void compile_edge(Target* tg, const std::string& src, const std::string& lang, const std::string& obj,
                    const std::vector<const Target*>& uses, const std::vector<std::string>& pre_build,
                    const std::vector<std::string>& order_only, const Props* sprops, const std::string& pch_of = {}) {
    std::string defines, incs, opts;
    auto add_unique = [](std::vector<std::string>& v, const std::string& x) {
      if (std::find(v.begin(), v.end(), x) == v.end()) v.push_back(x);
    };
    std::vector<std::string> d, inc, op;
    for (const std::string& x : values(prop_or(tg, "COMPILE_DEFINITIONS"), tg, lang, false)) add_unique(d, x);
    if (sprops) {  // the source's own come first
      auto it = sprops->find("INCLUDE_DIRECTORIES");
      if (it != sprops->end())
        for (const std::string& x : values(it->second, tg, lang, false)) add_unique(inc, x);
    }
    if (truthy(dirvar(tg->dir, "CMAKE_INCLUDE_CURRENT_DIR").value_or(""))) {
      add_unique(inc, tg->dir->binary);
      add_unique(inc, tg->dir->source);
    }
    for (const std::string& x : values(prop_or(tg, "INCLUDE_DIRECTORIES"), tg, lang, false)) add_unique(inc, x);
    for (const std::string& x : values(prop_or(tg, "COMPILE_OPTIONS"), tg, lang, false)) add_unique(op, x);
    for (const Target* u : uses) {
      for (const std::string& x : values(prop_or(u, "INTERFACE_COMPILE_DEFINITIONS"), u, lang, false)) add_unique(d, x);
      for (const std::string& x : values(prop_or(u, "INTERFACE_INCLUDE_DIRECTORIES"), u, lang, false)) add_unique(inc, x);
      for (const std::string& x : values(prop_or(u, "INTERFACE_COMPILE_OPTIONS"), u, lang, false)) add_unique(op, x);
    }
    if (sprops) {
      auto get = [&](const char* k) { auto it = sprops->find(k); return it == sprops->end() ? std::string() : it->second; };
      for (const std::string& x : split(get("COMPILE_DEFINITIONS"))) add_unique(d, x);
      for (const std::string& x : split(get("COMPILE_OPTIONS"))) add_unique(op, x);
    }
    for (std::string& x : op)
      if (x == "-fdiagnostics-color") x += "=always";  // as CMake's Ninja generator: the output is not a terminal
    // a shared library is compiled with <name>_EXPORTS (or DEFINE_SYMBOL, which may be empty for none)
    if (tg->type == "SHARED_LIBRARY" || tg->type == "MODULE_LIBRARY") {
      auto ds = tg->props.find("DEFINE_SYMBOL");
      std::string sym = ds != tg->props.end() ? ds->second : tg->name + "_EXPORTS";
      for (char& c : sym)
        if (!std::isalnum(static_cast<unsigned char>(c))) c = '_';
      if (!sym.empty()) add_unique(d, sym);
    }
    for (const std::string& x : d) defines += " " + shell_word("-D" + x);
    // -isystem for the SYSTEM directories and those of imported targets; the compiler's own /usr/include is not named
    auto dir_of_include = [&](const std::string& x) {
      std::string p = I_.abs_path(tg->dir->source, x);
      while (p.size() > 1 && p.back() == '/') p.pop_back();
      return p;
    };
    std::set<std::string> system;
    for (const std::string& x : values(prop_or(tg, "SYSTEM_INCLUDE_DIRECTORIES"), tg, lang, false)) system.insert(dir_of_include(x));
    for (const Target* u : uses)
      for (const char* p : {"INTERFACE_SYSTEM_INCLUDE_DIRECTORIES", "INTERFACE_INCLUDE_DIRECTORIES"}) {
        if (p[10] == 'I' && !u->imported) continue;
        for (const std::string& x : values(prop_or(u, p), u, lang, false)) system.insert(dir_of_include(x));
      }
    std::vector<std::string> plain, sys;
    for (const std::string& x : inc) {
      const std::string p = dir_of_include(x);
      if (p == "/usr/include") continue;
      add_unique(system.count(p) ? sys : plain, p);
    }
    for (const std::string& p : plain) incs += " " + shell_word("-I" + p);
    for (const std::string& p : sys) incs += " -isystem " + shell_word(p);
    std::string flags = std_flag(tg, lang);
    std::string bt = build_type_flags(tg->dir, lang);
    std::string user = dirvar(tg->dir, "CMAKE_" + lang + "_FLAGS").value_or("");
    std::string all;
    auto put = [&](const std::string& s) {
      if (!s.empty()) all += (all.empty() ? "" : " ") + s;
    };
    put(user);
    put(bt);
    put(flags);
    if (tg->type == "SHARED_LIBRARY" || tg->type == "MODULE_LIBRARY") put("-fPIC");
    else if (truthy(prop_or(tg, "POSITION_INDEPENDENT_CODE"))) put(tg->type == "EXECUTABLE" ? "-fPIE" : "-fPIC");
    if (const std::string vis = prop_or(tg, (lang + "_VISIBILITY_PRESET").c_str()); !vis.empty()) put("-fvisibility=" + vis);
    if (lang == "CXX" && truthy(prop_or(tg, "VISIBILITY_INLINES_HIDDEN"))) put("-fvisibility-inlines-hidden");
    if (const std::string cf = prop_or(tg, "COMPILE_FLAGS"); !cf.empty()) put(cf);
    if (truthy(dirvar(tg->dir, "CMAKE_COLOR_DIAGNOSTICS").value_or(""))) put("-fdiagnostics-color=always");
    for (const std::string& x : op) put(shell_word(x));
    if (sprops) {
      auto it = sprops->find("COMPILE_FLAGS");
      if (it != sprops->end()) put(it->second);
    }
    // the precompiled header: built once per target and language, force-included by the sources (GCC then finds the
    // .gch beside it; another compiler reads the header itself)
    std::vector<std::string> pch_deps;
    if (!pch_of.empty()) {
      put("-Winvalid-pch -x " + std::string(lang == "CXX" ? "c++-header" : "c-header") + " -include " + shell_word(pch_of));
    } else if (const std::string header = precompiled_header(tg, lang, uses, pre_build, order_only, sprops); !header.empty()) {
      put("-Winvalid-pch -include " + shell_word(header));
      pch_deps.push_back(rel(header));
      if (dirvar(tg->dir, "CMAKE_" + lang + "_COMPILER_ID").value_or("") == "GNU") pch_deps.push_back(rel(header + ".gch"));
    }
    std::string cmd = lang == "CXX" ? cxx_ : cc_;
    if (lang == "ASM") cmd = topvar("CMAKE_ASM_COMPILER").value_or(cc_);
    // CMAKE_<LANG>_COMPILER_LAUNCHER (a list) runs before the compiler, as in CMake
    for (const std::string& w : split(topvar("CMAKE_" + lang + "_COMPILER_LAUNCHER").value_or("")))
      if (!w.empty()) cmd = w + " " + cmd;
    std::string rname = lang + "_COMPILER";
    rule(rname, "  depfile = $DEP_FILE\n  deps = gcc\n  command = " + value_escape(cmd) +
                    " $DEFINES $INCLUDES $FLAGS -MD -MT $out -MF $DEP_FILE -o $out -c $in\n  description = Building " +
                    lang + " object $out");
    std::vector<std::string> deps = order_only;
    for (const std::string& p : pre_build) deps.push_back(p);
    std::vector<std::string> extra = pch_deps;
    if (sprops) {
      auto it = sprops->find("OBJECT_DEPENDS");
      if (it != sprops->end())
        for (const std::string& x : split(it->second)) extra.push_back(rel(I_.abs_path(tg->dir->binary, x)));
    }
    // the full path, as CMake (__FILE__); a generated source as the edge that makes it names it, so ninja joins the two
    edge(rel(obj), rname, " " + path_escape(src), deps_text(extra, deps));
    body_ += "  DEP_FILE = " + value_escape(rel(obj) + ".d") + "\n";
    body_ += "  DEFINES = " + value_escape(trim(defines)) + "\n";
    body_ += "  INCLUDES = " + value_escape(trim(incs)) + "\n";
    body_ += "  FLAGS = " + value_escape(trim(all)) + "\n";
    const std::string export_it = prop_or(tg, "EXPORT_COMPILE_COMMANDS");
    if (truthy(export_it.empty() ? topvar("CMAKE_EXPORT_COMPILE_COMMANDS").value_or("") : export_it)) {
      std::string line = cmd;
      for (const std::string& part : {trim(defines), trim(incs), trim(all)})
        if (!part.empty()) line += " " + part;
      line += " -o " + shell_word(rel(obj)) + " -c " + shell_word(src);
      compile_commands_.push_back("{\n  \"directory\": " + json_string(top_bin_) + ",\n  \"command\": " + json_string(line) +
                                  ",\n  \"file\": " + json_string(src) + ",\n  \"output\": " + json_string(rel(obj)) + "\n}");
    }
    if (is_generated(src) && rel(src) != src && joined_.insert(src).second) emit_phony(src, " " + path_escape(rel(src)), {});
  }

  // The header a source of TG in LANG force-includes (empty: none), with its .gch edge written on first use.
  std::string precompiled_header(Target* tg, const std::string& lang, const std::vector<const Target*>& uses,
                                 const std::vector<std::string>& pre_build, const std::vector<std::string>& order_only,
                                 const Props* sprops) {
    if (lang != "C" && lang != "CXX") return "";
    if (sprops) {
      auto it = sprops->find("SKIP_PRECOMPILE_HEADERS");
      if (it != sprops->end() && truthy(it->second)) return "";
    }
    const std::string disabled = prop_or(tg, "DISABLE_PRECOMPILE_HEADERS");
    if (truthy(disabled.empty() ? dirvar(tg->dir, "CMAKE_DISABLE_PRECOMPILE_HEADERS").value_or("") : disabled)) return "";
    auto header_of = [&](const Target* x) {
      return x->dir->binary + "/CMakeFiles/" + x->name + ".dir/cmake_pch." + (lang == "CXX" ? "hxx" : "h");
    };
    if (const std::string from = prop_or(tg, "PRECOMPILE_HEADERS_REUSE_FROM"); !from.empty()) {
      const Target* other = I_.find_target(from);  // its own sources write the edge
      return other && !prop_or(other, "PRECOMPILE_HEADERS").empty() ? header_of(other) : std::string();
    }
    std::vector<std::string> headers;
    auto collect = [&](const Target* x, const char* prop) {
      for (const std::string& h : values(prop_or(x, prop), x, lang, false))
        if (!h.empty() && std::find(headers.begin(), headers.end(), h) == headers.end()) headers.push_back(h);
    };
    collect(tg, "PRECOMPILE_HEADERS");
    for (const Target* u : uses) collect(u, "INTERFACE_PRECOMPILE_HEADERS");
    if (headers.empty()) return "";
    const std::string header = header_of(tg);
    if (pch_written_.insert(header).second) {
      std::string text = "/* generated by nfcast-cmake */\n\n#pragma GCC system_header\n";
      if (lang == "CXX") text += "#ifdef __cplusplus\n";
      for (const std::string& h : headers)
        text += "#include " + (h.front() == '<' || h.front() == '"' ? h : "\"" + h + "\"") + "\n";
      if (lang == "CXX") text += "#endif // __cplusplus\n";
      files.push_back({header, text});
      if (dirvar(tg->dir, "CMAKE_" + lang + "_COMPILER_ID").value_or("") == "GNU") {
        const std::string source = header + (lang == "CXX" ? ".cxx" : ".c");
        files.push_back({source, "/* generated by nfcast-cmake */\n"});
        compile_edge(tg, source, lang, header + ".gch", uses, pre_build, order_only, nullptr, header);
      }
    }
    return header;
  }

  // A custom command as a stamp edge (PRE_BUILD, PRE_LINK, POST_BUILD). Returns the stamp file's path (abs).
  std::string stamp_custom(Target* tg, const CustomCmd& c, const std::string& kind, const std::vector<std::string>& implicit) {
    std::string stamp = tg->dir->binary + "/CMakeFiles/" + tg->name + "." + kind;
    std::string cmd = command_line(c, tg->dir, tg);
    custom_rule();
    edge(rel(stamp), "CUSTOM_COMMAND", "", deps_text(implicit, {}));
    body_ += "  COMMAND = " + value_escape(cmd) + "\n";
    body_ += "  DESC = " + value_escape(c.comment.empty() ? "Running " + kind + " steps of " + tg->name : c.comment) + "\n";
    return stamp;
  }

  void custom_rule() {
    rule("CUSTOM_COMMAND", "  command = $COMMAND\n  description = $DESC\n  restat = 1");
  }

  // The shell line of a custom command's steps, in the working directory.
  std::string command_line(const CustomCmd& c, const Dir* d, const Target* self) {
    std::string wd = c.wd.empty() ? d->binary : I_.abs_path(d->binary, c.wd);
    std::string line = "cd " + shell_word(wd);
    for (const auto& cmd : c.commands) {
      if (cmd.empty()) continue;
      std::string s;
      bool first = true;
      for (std::size_t k = 0; k < cmd.size(); ++k) {
        std::string w = genex(cmd[k], self, "", false);
        // as cmake: an argument that a generator expression turns into nothing is dropped
        if (w.empty()) continue;
        // a command named after an executable target runs the file it builds
        if (first) {
          Target* x = I_.find_target(w);
          if (x && x->type == "EXECUTABLE") {
            w = output(x);
            // cross-compiling: the built program runs under CMAKE_CROSSCOMPILING_EMULATOR (node, for Emscripten), as in CMake
            if (truthy(topvar("CMAKE_CROSSCOMPILING").value_or("")))
              for (const std::string& e : split(topvar("CMAKE_CROSSCOMPILING_EMULATOR").value_or("")))
                if (!e.empty()) s += (s.empty() ? "" : " ") + shell_word(e);
          }
        }
        first = false;
        s += (s.empty() ? "" : " ") + shell_word(w);
      }
      if (s.empty()) continue;
      line += " && " + s;
    }
    return line;
  }

  // The custom commands of a directory: OUTPUT steps, and custom targets.
  void dir_custom(const Dir* d) {
    for (const CustomCmd& c : d->custom) {
      if (!c.when.empty()) continue;
      custom_rule();
      std::string outs, deps;
      for (const std::string& o : c.outputs) outs += " " + path_escape(rel(I_.abs_path(d->binary, o)));
      for (const std::string& x : c.deps) {
        Target* t = I_.find_target(x);
        if (t) deps += " " + path_escape(t->name);
        else deps += " " + path_escape(rel(dep_path(d, x)));
      }
      std::string first = c.outputs.empty() ? std::string() : I_.abs_path(d->binary, c.outputs[0]);
      std::string desc = c.comment.empty() ? "Generating " + rel(first) : c.comment;
      std::string cmd = command_line(c, d, nullptr);
      body_ += "build" + outs + ": CUSTOM_COMMAND" + (deps.empty() ? "" : " |" + deps) + "\n";
      body_ += "  COMMAND = " + value_escape(cmd) + "\n";
      body_ += "  DESC = " + value_escape(desc) + "\n";
    }
    for (const auto& t : I_.targets) {
      Target* tg = t.second.get();
      if (tg->dir != d || tg->type != "UTILITY") continue;
      std::vector<std::string> deps;
      for (const std::string& x : split(prop_or(tg, "__DEPENDS"))) deps.push_back(x);
      std::string dep_list;
      for (const std::string& x : split(prop_or(tg, "SOURCES"))) dep_list += " " + path_escape(rel(I_.abs_path(d->source, x)));
      for (const std::string& x : deps) dep_list += " " + path_escape(x);
      bool has_cmd = false;
      for (const CustomCmd& c : tg->custom) {
        if (!c.when.empty()) continue;
        if (!c.commands.empty()) has_cmd = true;
        for (const std::string& x : c.deps) {
          Target* dep = I_.find_target(x);
          dep_list += " " + path_escape(dep ? dep->name : rel(dep_path(d, x)));
        }
      }
      if (has_cmd) {
        std::string stamp = d->binary + "/CMakeFiles/" + tg->name;
        std::string cmd, comment;
        for (const CustomCmd& c : tg->custom) {
          if (!c.when.empty() || c.commands.empty()) continue;
          cmd += (cmd.empty() ? "" : " && ") + command_line(c, d, tg);
          if (comment.empty()) comment = c.comment;
        }
        custom_rule();
        body_ += "build " + path_escape(rel(stamp)) + ": CUSTOM_COMMAND" + (dep_list.empty() ? "" : " |" + dep_list) + "\n";
        body_ += "  COMMAND = " + value_escape(cmd) + "\n";
        body_ += "  DESC = " + value_escape(comment.empty() ? "Built target " + tg->name : comment) + "\n";
        emit_phony(tg->name, " " + path_escape(rel(stamp)), {});
      } else {
        emit_phony(tg->name, dep_list, {});
      }
      if (!prop_or(tg, "__ALL").empty()) all_add(d, path_escape(tg->name));
    }
  }

  // "<dir>/all" for every directory, as CMake's Ninja generator writes them: the top one is "all", and each builds its
  // own targets and the "all" of its subdirectories.
  void dir_all(const Dir* d, bool top) {
    std::string list;
    std::set<std::string> seen;
    auto add = [&](const std::string& x) {
      if (seen.insert(x).second) list += " " + x;
    };
    for (Target* tg : I_.target_order) {
      if (tg->dir != d || !tg->alias_of.empty() || tg->imported || tg->type == "UTILITY" || tg->type == "INTERFACE_LIBRARY") continue;
      if (truthy(prop_or(tg, "EXCLUDE_FROM_ALL"))) continue;  // built by name only
      std::string f = output(tg);
      if (!f.empty()) add(path_escape(rel(f)));
    }
    auto it = all_.find(d);
    if (it != all_.end())
      for (const std::string& x : it->second) add(x);
    for (const Dir* c : d->subdirs) {
      auto excluded = [](const Dir* x) { auto it = x->props.find("EXCLUDE_FROM_ALL"); return it != x->props.end() && truthy(it->second); };
      if (excluded(c) && !excluded(d)) continue;
      std::string name = relpath(top_bin_, c->binary) + "/all";
      add(path_escape(name));
    }
    std::string name = top ? std::string("all") : relpath(top_bin_, d->binary) + "/all";
    body_ += "build " + path_escape(name) + ": phony" + list + "\n";
    for (const Dir* c : d->subdirs) dir_all(c, false);
  }

  // ---- install ----
  // One step per file: mkdir, echo, copy and chmod, run as one shell line. DESTDIR is read when the install runs, as in
  // CMake. The "install" target runs the steps of the rules that are not EXCLUDE_FROM_ALL, and "install/<component>" the
  // steps of one component; each runs every time (its output file is never made), after "all" and the artifacts.
  struct Step {
    std::string component, cmd;
    bool excluded = false;
    std::vector<std::string> deps;  // built files the step needs
  };

  bool config_matches(const std::vector<std::string>& cfgs) const {
    if (cfgs.empty()) return true;
    for (const std::string& c : cfgs)
      if (upper(c) == upper(config_)) return true;
    return false;
  }

  // The mode of a PERMISSIONS list (the list replaces the default, as in CMake).
  unsigned perm_mode(const std::vector<std::string>& ps, unsigned def) {
    if (ps.empty()) return def;
    unsigned m = 0;
    for (const std::string& p : ps) {
      std::string u = upper(p);
      if (u == "OWNER_READ") m |= 0400;
      else if (u == "OWNER_WRITE") m |= 0200;
      else if (u == "OWNER_EXECUTE") m |= 0100;
      else if (u == "GROUP_READ") m |= 040;
      else if (u == "GROUP_WRITE") m |= 020;
      else if (u == "GROUP_EXECUTE") m |= 010;
      else if (u == "WORLD_READ") m |= 04;
      else if (u == "WORLD_WRITE") m |= 02;
      else if (u == "WORLD_EXECUTE") m |= 01;
      else if (u == "SETUID") m |= 04000;
      else if (u == "SETGID") m |= 02000;
      else fail("install given unknown permission \"" + p + "\"");
    }
    return m;
  }

  static std::string octal(unsigned m) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "%o", m);
    return buf;
  }

  // install(DIRECTORY ... FILES_MATCHING): the files of the tree that match an include PATTERN (all, when there is none)
  // and no EXCLUDE pattern, with their directories. find does the filtering when the install runs, so the tree is read
  // then, as in CMake. Known difference: the echo line names the directory, not each file.
  void install_filtered(const InstallRule& r, const std::string& prefix, std::vector<Step>& out) {
    std::string dir = r.destination.empty() || r.destination[0] != '/' ? prefix + "/" + r.destination : r.destination;
    while (dir.size() > 1 && dir.back() == '/') dir.pop_back();
    const std::string D = "\"${DESTDIR}\"" + shell_word(dir);
    std::string src = r.item;
    const bool contents = src.size() > 1 && src.back() == '/';
    while (src.size() > 1 && src.back() == '/') src.pop_back();
    const std::size_t slash = src.rfind('/');
    const std::string parent = contents ? src : slash == std::string::npos || slash == 0 ? "/" : src.substr(0, slash);
    const std::string base = contents ? std::string() : src.substr(slash + 1);
    const std::string B = contents ? D : D + "/" + shell_word(base);  // the installed directory
    const std::string start = contents ? std::string(".") : "./" + shell_word(base);
    std::string sel;  // the find expression: excluded names are pruned, then the files that match
    // CMake searches the full path for a REGEX; find matches all of "./dir/..." , so an unanchored side gets ".*"
    auto regex = [](std::string r) {
      std::string pre = ".*", post = ".*";
      if (!r.empty() && r.front() == '^') {
        r.erase(0, 1);
        if (r.compare(0, 2, ".*") != 0) pre = ".*/";
        else pre.clear();
      }
      if (!r.empty() && r.back() == '$' && (r.size() < 2 || r[r.size() - 2] != '\\')) r.pop_back(), post.clear();
      return "-regex " + shell_word(pre + "(" + r + ")" + post);
    };
    auto any = [&](const std::vector<std::string>& names, const std::vector<std::string>& regexes) {
      std::string out;
      for (const std::string& n : names) out += (out.empty() ? "" : "-o ") + ("-name " + shell_word(n) + " ");
      for (const std::string& r : regexes) out += (out.empty() ? "" : "-o ") + (regex(r) + " ");
      return out;
    };
    if (!r.exclude_patterns.empty() || !r.exclude_regexes.empty()) sel += "\\( " + any(r.exclude_patterns, r.exclude_regexes) + "\\) -prune -o ";
    sel += "-type f ";
    // (without FILES_MATCHING a pattern only selects which files get other permissions)
    if (r.files_matching && (!r.include_patterns.empty() || !r.include_regexes.empty())) sel += "\\( " + any(r.include_patterns, r.include_regexes) + "\\) ";
    std::string line = "mkdir -p " + D + " && echo \"-- Installing: ${DESTDIR}\"" + shell_word(contents ? dir : dir + "/" + base);
    line += " && (cd " + shell_word(parent) + " && find " + start + " -regextype posix-extended " + sel + "-exec cp -f " +
            std::string(r.source_permissions ? "-p " : "") + "--parents -t " + D + " {} +)";
    if (!r.source_permissions)
      line += " && { [ ! -d " + B + " ] || { find " + B + " -type d -exec chmod 755 {} + && find " + B +
              " -type f -exec chmod 644 {} +; }; }";
    if (r.optional) line = "if [ -d " + shell_word(src) + " ]; then " + line + "; fi";
    Step st;
    st.component = r.component;
    st.cmd = line;
    st.excluded = r.exclude_from_all;
    out.push_back(st);
  }

  // The steps of one rule. An artifact of a target is built, so the step depends on its file.
  void install_steps(const Dir* d, const InstallRule& rule, const std::string& prefix, std::vector<Step>& out) {
    for (const Dir* x = d; x; x = x->parent) {  // cmake installs nothing of an EXCLUDE_FROM_ALL subdirectory
      auto it = x->props.find("EXCLUDE_FROM_ALL");
      if (it != x->props.end() && truthy(it->second)) return;
    }
    InstallRule r = rule;
    const Target* of = r.kind == "TARGET" ? I_.find_target(r.item) : nullptr;
    r.destination = genex(r.destination, of, "", false);
    if (r.kind == "FILE" || r.kind == "PROGRAM" || r.kind == "DIRECTORY") r.item = genex(r.item, of, "", false);
    if (r.kind == "CODE" || r.kind == "SCRIPT") {  // run the script with cmake -P, as CMake's install does
      std::string cfg = topvar("CMAKE_BUILD_TYPE").value_or("");
      Step st;
      st.component = r.component;
      st.cmd = shell_word(topvar("CMAKE_COMMAND").value_or("cmake")) + " -DCMAKE_INSTALL_PREFIX=" + shell_word(prefix) + " -DCMAKE_INSTALL_CONFIG_NAME=" + shell_word(cfg) +
               " -DCMAKE_INSTALL_COMPONENT=" + shell_word(r.component) + " -P " + shell_word(r.item);
      st.excluded = r.exclude_from_all;
      out.push_back(st);
      return;
    }
    if (r.kind == "DIRECTORY" && (r.files_matching || !r.exclude_patterns.empty() || !r.exclude_regexes.empty())) {
      install_filtered(r, prefix, out);
      return;
    }
    struct Item {
      std::string src, mode_text, dep;
      bool dir = false, source_perms = false;
      std::string sub;  // a directory below the destination
    };
    std::vector<Item> items;
    if (r.kind == "FILE" || r.kind == "PROGRAM") {
      items.push_back(Item{r.item, octal(perm_mode(r.permissions, r.kind == "PROGRAM" ? 0755 : 0644)), "", false, false, ""});
    } else if (r.kind == "DIRECTORY") {
      items.push_back(Item{r.item, "", "", true, r.source_permissions, ""});
    } else if (r.kind == "EXPORT") {  // the export file that install_rules wrote under the binary directory
      for (const std::string& f : {r.export_file, export_config_file(r.export_file)})
        items.push_back(Item{top_bin_ + "/CMakeFiles/Export/" + f, octal(perm_mode(r.permissions, 0644)), "", false, false, ""});
    } else {  // TARGET
      Target* tg = I_.find_target(r.item);
      if (!tg) fail("install TARGETS given target \"" + r.item + "\" which does not exist.");
      if (tg->imported) fail("install TARGETS given imported target \"" + r.item + "\".");
      if (r.artifact.compare(0, 9, "FILE_SET:") == 0) {  // each header keeps its place below its base directory
        const std::string set = r.artifact.substr(9);
        const std::vector<std::string> bases = split(prop_or(tg, ("__FILE_SET_BASES_" + set).c_str()));
        for (const std::string& f : split(prop_or(tg, ("__FILE_SET_FILES_" + set).c_str()))) {
          std::string sub;
          for (const std::string& b : bases)
            if (f.compare(0, b.size() + 1, b + "/") == 0) {
              const std::string in = f.substr(b.size() + 1);
              if (in.find('/') != std::string::npos) sub = in.substr(0, in.rfind('/'));
              break;
            }
          items.push_back(Item{f, octal(perm_mode(r.permissions, 0644)), "", false, false, sub});
        }
      } else if (r.artifact == "OBJECTS") {  // an object library's objects, as CMake lays them out
        if (tg->type == "OBJECT_LIBRARY") {
          const std::string cfg = topvar("CMAKE_BUILD_TYPE").value_or("");
          const std::string root = tg->dir->binary + "/CMakeFiles/" + tg->name + ".dir/";
          for (const std::string& o : object_files(tg)) {
            const std::string in = o.substr(root.size());
            std::string sub = "objects" + (cfg.empty() ? std::string() : "-" + cfg) + "/" + tg->name;
            if (in.find('/') != std::string::npos) sub += "/" + in.substr(0, in.rfind('/'));
            items.push_back(Item{o, octal(perm_mode(r.permissions, 0644)), o, false, false, sub});
          }
        }
      } else if (r.artifact == "PUBLIC_HEADER" || r.artifact == "PRIVATE_HEADER") {
        for (const std::string& x : split(prop_or(tg, r.artifact.c_str()))) {
          items.push_back(Item{I_.abs_path(tg->dir->source, x), octal(perm_mode(r.permissions, 0644)), "", false, false, ""});
        }
      } else {
        bool matches = (r.artifact == "RUNTIME" && tg->type == "EXECUTABLE") ||
                       (r.artifact == "LIBRARY" && (tg->type == "SHARED_LIBRARY" || tg->type == "MODULE_LIBRARY")) ||
                       (r.artifact == "ARCHIVE" && tg->type == "STATIC_LIBRARY");
        std::string file = matches ? output(tg) : std::string();
        if (!file.empty()) {
          const auto no_exe = topvar("CMAKE_INSTALL_SO_NO_EXE");
          unsigned def = r.artifact == "ARCHIVE" || (r.artifact == "LIBRARY" && (no_exe ? truthy(*no_exe) : exists("/etc/debian_version"))) ? 0644 : 0755;
          const SoNames so = r.artifact == "LIBRARY" ? so_names(tg) : SoNames{file, file};
          const auto again = relinked_.find(tg);
          if (again != relinked_.end()) items.push_back(Item{again->second, octal(perm_mode(r.permissions, def)), again->second, false, false, ""});
          else items.push_back(Item{so.real, octal(perm_mode(r.permissions, def)), file, false, false, ""});
          if (so.soname != so.real) items.push_back(Item{so.soname, "", file, false, false, ""});  // the links, as links
          if (file != so.real) items.push_back(Item{file, "", file, false, false, ""});
        }
      }
    }
    std::string dir = r.destination.empty() || r.destination[0] != '/' ? prefix + "/" + r.destination : r.destination;
    while (dir.size() > 1 && dir.back() == '/') dir.pop_back();
    const std::string top = dir;
    for (const Item& it : items) {
      const std::string dir = it.sub.empty() ? top : top + "/" + it.sub;
      const std::string D = "\"${DESTDIR}\"" + shell_word(dir);  // the destination, made absolute by DESTDIR
      std::string base = r.rename.empty() || it.dir ? basename_of(it.src) : r.rename;
      std::string line = "mkdir -p " + D + " && echo \"-- Installing: ${DESTDIR}\"" + shell_word(dir + "/" + base);
      if (it.dir) {
        // a trailing slash copies the contents of the directory into the destination itself
        const bool contents = it.src.size() > 1 && it.src.back() == '/';
        const std::string from = contents ? shell_word(it.src.substr(0, it.src.size() - 1)) + "/." : shell_word(it.src);
        const std::string into = contents ? D : D + "/" + shell_word(base);
        line += " && cp -R" + std::string(it.source_perms ? "p" : "") + " " + from + " " + D + "/";
        if (!it.source_perms) {
          line += " && find " + into + " -type d -exec chmod 755 {} +";
          line += " && find " + into + " -type f -exec chmod 644 {} +";
        }
      } else {  // a symbolic link is installed as one, as CMake does (and has no mode of its own)
        line += " && cp -P --remove-destination " + shell_word(it.src) + " " + D + "/" + shell_word(base);
        if (!it.mode_text.empty()) line += " && { [ -L " + D + "/" + shell_word(base) + " ] || chmod " + it.mode_text + " " + D + "/" + shell_word(base) + "; }";
      }
      if (r.optional) line = "if [ -e " + shell_word(it.src) + " ]; then " + line + "; fi";
      Step st;
      st.component = r.component;
      st.cmd = line;
      st.excluded = r.exclude_from_all;
      if (!it.dep.empty()) st.deps.push_back(it.dep);
      out.push_back(st);
    }
  }

  // ---- install(EXPORT) ----
  // The export file: the targets of the set as IMPORTED targets, at the place their artifacts are installed, with their
  // INTERFACE properties. A simplified file, not CMake's text: the header finds the prefix from the file's own place,
  // INSTALL_INTERFACE directories are relative to that prefix, and BUILD_INTERFACE values are left out.
  static std::string relocated(const std::string& dest) {
    return dest.empty() || dest[0] == '/' ? dest : "${_IMPORT_PREFIX}/" + dest;
  }

  static std::string quoted_list(const std::vector<std::string>& items) {
    std::string out = "\"";
    for (std::size_t k = 0; k < items.size(); ++k) {
      if (k) out += ";";
      for (char c : items[k]) {
        if (c == '"' || c == '\\') out += '\\';
        out += c;
      }
    }
    return out + "\"";
  }

  // One item of an INTERFACE_ property, as the export file writes it.
  // BUILD: the file of export(), read in the build tree, so $<BUILD_INTERFACE:> is kept and $<INSTALL_INTERFACE:> dropped
  static std::vector<std::string> export_items(const std::string& list, bool include_dirs, bool build) {
    std::vector<std::string> out;
    for (const std::string& x : split(list)) {
      if (x.rfind(build ? "$<INSTALL_INTERFACE:" : "$<BUILD_INTERFACE:", 0) == 0) continue;
      std::string v = x;
      if (build && v.rfind("$<BUILD_INTERFACE:", 0) == 0 && v.back() == '>') v = v.substr(18, v.size() - 19);
      else if (v.rfind("$<INSTALL_INTERFACE:", 0) == 0 && v.back() == '>') {
        v = v.substr(20, v.size() - 21);
        if (include_dirs) v = relocated(v);
      }
      out.push_back(v);
    }
    return out;
  }

  // An export file <stem>.cmake comes with <stem>-<config>.cmake ("noconfig" without a build type), as CMake writes them:
  // the artifacts' places are per configuration, so two build types can share a prefix.
  static std::string export_stem(const std::string& file) {
    return file.size() > 6 && file.compare(file.size() - 6, 6, ".cmake") == 0 ? file.substr(0, file.size() - 6) : file;
  }
  std::string export_config_file(const std::string& file) const {
    std::string c = config_.empty() ? std::string("noconfig") : config_;
    for (char& ch : c)
      if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    return export_stem(file) + "-" + c + ".cmake";
  }

  std::string export_text(const InstallRule& ex, const std::vector<const InstallRule*>& every, std::string& per_config, bool build = false) {
    std::vector<std::string> members;  // the targets of the set, in order
    std::set<std::string> names;
    for (const InstallRule* r : every)
      if (r->kind == "TARGET" && r->export_name == ex.item && names.insert(r->item).second) members.push_back(r->item);
    const std::string ns = ex.export_namespace;
    std::string text = "# Generated by nfcast-cmake: a simplified export file of the set \"" + ex.item + "\" (not CMake's file).\n";
    text += "get_filename_component(_IMPORT_PREFIX \"${CMAKE_CURRENT_LIST_FILE}\" PATH)\n";
    std::size_t depth = 0;  // the parts of the relative destination: the file is that deep under the prefix
    if (!ex.destination.empty() && ex.destination[0] != '/') {
      for (std::size_t k = 0; k < ex.destination.size(); ++k)
        if (ex.destination[k] != '/' && (k == 0 || ex.destination[k - 1] == '/')) ++depth;
    }
    for (std::size_t k = 0; k < depth; ++k) text += "get_filename_component(_IMPORT_PREFIX \"${_IMPORT_PREFIX}\" PATH)\n";
    text += "if(_IMPORT_PREFIX STREQUAL \"/\")\n  set(_IMPORT_PREFIX \"\")\nendif()\n\n";
    per_config = text;
    const std::string config = config_.empty() ? std::string("NOCONFIG") : upper(config_);
    for (const std::string& name : members) {
      Target* tg = I_.find_target(name);
      if (!tg) fail("install(EXPORT \"" + ex.item + "\") given target \"" + name + "\" which does not exist.");
      bool exe = tg->type == "EXECUTABLE";
      std::string kind, artifact;
      if (exe) { artifact = "RUNTIME"; }
      else if (tg->type == "STATIC_LIBRARY") { kind = "STATIC"; artifact = "ARCHIVE"; }
      else if (tg->type == "SHARED_LIBRARY") { kind = "SHARED"; artifact = "LIBRARY"; }
      else if (tg->type == "MODULE_LIBRARY") { kind = "MODULE"; artifact = "LIBRARY"; }
      else if (tg->type == "INTERFACE_LIBRARY" || tg->type == "OBJECT_LIBRARY") { kind = "INTERFACE"; }  // no file is installed
      else fail("install(EXPORT \"" + ex.item + "\") given target \"" + name + "\" which cannot be exported.");
      const std::string full = ns + name;
      text += "if(NOT TARGET " + full + ")\n";  // the package may be found again
      text += exe ? "add_executable(" + full + " IMPORTED)\n" : "add_library(" + full + " " + kind + " IMPORTED)\n";
      std::vector<std::pair<std::string, std::string>> props;
      std::vector<std::string> incs = export_items(prop_or(tg, "INTERFACE_INCLUDE_DIRECTORIES"), true, build);
      if (!incs.empty()) props.push_back({"INTERFACE_INCLUDE_DIRECTORIES", quoted_list(incs)});
      std::vector<std::string> defs = export_items(prop_or(tg, "INTERFACE_COMPILE_DEFINITIONS"), false, build);
      if (!defs.empty()) props.push_back({"INTERFACE_COMPILE_DEFINITIONS", quoted_list(defs)});
      std::vector<std::string> opts = export_items(prop_or(tg, "INTERFACE_COMPILE_OPTIONS"), false, build);
      if (!opts.empty()) props.push_back({"INTERFACE_COMPILE_OPTIONS", quoted_list(opts)});
      std::vector<std::string> links = export_items(prop_or(tg, "INTERFACE_LINK_LIBRARIES"), false, build);
      for (std::string& x : links) {  // a target of the set, bare or $<LINK_ONLY:>: its name in the namespace
        const bool only = x.rfind("$<LINK_ONLY:", 0) == 0 && x.back() == '>';
        const std::string name = only ? x.substr(12, x.size() - 13) : x;
        if (names.count(name)) x = only ? "$<LINK_ONLY:" + ns + name + ">" : ns + name;
      }
      if (!links.empty()) props.push_back({"INTERFACE_LINK_LIBRARIES", quoted_list(links)});
      std::string location;
      if (build && !artifact.empty()) location = "\"" + output(tg) + "\"";
      else if (!artifact.empty()) {  // where the artifact is installed, if it is
        for (const InstallRule* r : every) {
          if (r->kind == "TARGET" && r->item == name && r->artifact == artifact) {
            location = "\"" + relocated(r->destination) + "/" + basename_of(output(tg)) + "\"";
            break;
          }
        }
      }
      if (!props.empty()) {
        text += "set_target_properties(" + full + " PROPERTIES\n";
        for (const auto& p : props) text += "  " + p.first + " " + p.second + "\n";
        text += ")\n";
      }
      text += "endif()\n\n";
      if (!location.empty())
        per_config += "set_property(TARGET " + full + " APPEND PROPERTY IMPORTED_CONFIGURATIONS " + config + ")\n" +
                      "set_target_properties(" + full + " PROPERTIES IMPORTED_LOCATION_" + config + " " + location + ")\n";
    }
    const std::string stem = export_stem(basename_of(build ? ex.item : ex.export_file));
    text += "file(GLOB _nfcast_config_files \"${CMAKE_CURRENT_LIST_DIR}/" + stem + "-*.cmake\")\n"
            "foreach(_nfcast_config_file IN LISTS _nfcast_config_files)\n  include(\"${_nfcast_config_file}\")\nendforeach()\n"
            "unset(_nfcast_config_file)\nunset(_nfcast_config_files)\n";
    return text;
  }

  void install_rules() {
    std::string prefix = topvar("CMAKE_INSTALL_PREFIX").value_or("/usr/local");
    while (prefix.size() > 1 && prefix.back() == '/') prefix.pop_back();
    std::vector<Step> steps;
    std::vector<const InstallRule*> every;
    for (const auto& dp : I_.dirs)
      for (const InstallRule& r : dp->install) every.push_back(&r);
    for (const InstallRule* r : every)
      if (r->kind == "EXPORT" && r->unsupported.empty())
      {
        std::string per_config;
        files.push_back({top_bin_ + "/CMakeFiles/Export/" + r->export_file, export_text(*r, every, per_config)});
        files.push_back({top_bin_ + "/CMakeFiles/Export/" + export_config_file(r->export_file), per_config});
      }
    // export(TARGETS): the same text, for the targets named, written to the file the command gave
    for (const auto& be : I_.build_exports) {
      std::vector<InstallRule> rules;
      rules.reserve(be.targets.size() + 1);
      InstallRule ex;
      ex.kind = "EXPORT";
      ex.item = be.file;
      ex.export_namespace = be.ns;
      std::vector<std::string> named = be.targets;
      if (!be.set.empty())
        for (const auto& dp : I_.dirs)
          for (const InstallRule& r : dp->install)
            if (r.kind == "TARGET" && r.export_name == be.set) named.push_back(r.item);
      for (const std::string& name : named) {
        InstallRule r;
        r.kind = "TARGET";
        r.item = name;
        r.export_name = be.file;
        rules.push_back(r);
      }
      std::vector<const InstallRule*> members;
      for (const InstallRule& r : rules) members.push_back(&r);
      std::string per_config;
      files.push_back({be.file, export_text(ex, members, per_config, true)});
      files.push_back({export_config_file(be.file), per_config});
    }
    for (const auto& gf : I_.generated_files) files.push_back({gf.file, genex(gf.content, nullptr, "", false)});
    for (const auto& dp : I_.dirs)  // install(CODE): the script text, written where install_steps will run it
      for (const InstallRule& r : dp->install)
        if (r.kind == "CODE" && r.unsupported.empty()) files.push_back({r.item, r.code});
    for (const auto& dp : I_.dirs) {
      for (const InstallRule& r : dp->install) {
        if (!r.unsupported.empty()) fail(r.unsupported);
        if (!config_matches(r.configs)) continue;
        install_steps(dp.get(), r, prefix, steps);
      }
    }
    install_script(prefix);
    // the targets, components and steps, in order
    std::set<std::string> comps;
    for (const Step& st : steps) comps.insert(st.component);
    auto emit = [&](const std::string& util, const std::vector<const Step*>& list) {
      std::string cmd, deps;
      std::set<std::string> seen;
      for (const Step* st : list) {
        cmd += (cmd.empty() ? "" : " && ") + st->cmd;
        for (const std::string& x : st->deps)
          if (seen.insert(x).second) deps += " " + path_escape(rel(x));
      }
      if (cmd.empty()) cmd = ":";
      custom_rule();
      body_ += "build " + path_escape(util) + ": CUSTOM_COMMAND ||" + " " + path_escape("all") + deps + "\n";
      body_ += "  COMMAND = " + value_escape(cmd) + "\n";
      body_ += "  DESC = Installing\n";
    };
    std::vector<const Step*> all_steps;
    for (const Step& st : steps)
      if (!st.excluded) all_steps.push_back(&st);
    const std::string util = "CMakeFiles/install.util";
    emit(util, all_steps);
    if (!I_.find_target("install")) body_ += "build install: phony " + path_escape(util) + "\n";
    for (const std::string& c : comps) {
      std::vector<const Step*> list;
      for (const Step& st : steps)
        if (st.component == c) list.push_back(&st);
      std::string cu = "CMakeFiles/install-" + c + ".util";
      emit(cu, list);
      body_ += "build " + path_escape("install/" + c) + ": phony " + path_escape(cu) + "\n";
    }
  }

  // ---- tests ----
  // CTestTestfile.cmake in each directory with testing enabled, as CMake writes it (ctest reads them: CMake's, or
  // tools/cmake's), and the "test" target that runs it.
  static std::string test_word(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
      if (c == '\\' || c == '"' || c == '$') out += '\\';
      out += c;
    }
    return out + "\"";
  }
  static std::string test_name(const std::string& s) {
    std::string eq = "=";
    while (s.find("]" + eq + "]") != std::string::npos) eq += "=";
    return "[" + eq + "[" + s + "]" + eq + "]";
  }
  bool tests_enabled(const Dir* d) { return truthy(dirvar(d, "CMAKE_TESTING_ENABLED").value_or("")); }

  // One test's lines: the command with its target replaced by the program, and the properties.
  std::string test_lines(const Dir* d, const std::string& name, const Props& props) {
    auto get = [&](const char* k) {
      auto it = props.find(k);
      return it == props.end() ? std::string() : it->second;
    };
    const bool named = !get("__NAMED").empty();
    std::vector<std::string> args;
    const std::string joined = get("__COMMAND");
    for (std::size_t from = 0; !joined.empty();) {
      const std::size_t to = joined.find('\x1f', from);
      std::string a = joined.substr(from, to == std::string::npos ? std::string::npos : to - from);
      if (named) {
        a = genex(a, nullptr, "", false);
        if (!get("__EXPAND_LISTS").empty()) {
          for (std::string& x : split(a)) args.push_back(std::move(x));
        } else
          args.push_back(a);
      } else
        args.push_back(a);
      if (to == std::string::npos) break;
      from = to + 1;
    }
    if (named && !args.empty()) {
      Target* tg = I_.find_target(args[0]);
      if (tg && tg->type == "EXECUTABLE") {
        args[0] = output(tg);
        const std::vector<std::string> emulator = split(prop_or(tg, "CROSSCOMPILING_EMULATOR"));
        args.insert(args.begin(), emulator.begin(), emulator.end());
      }
    }
    std::string text = "add_test(" + test_name(name);
    for (const std::string& a : args) text += " " + test_word(a);
    text += ")\n";
    std::string set;
    for (const auto& p : props)
      if (p.first.compare(0, 2, "__") != 0) set += " " + p.first + " " + test_word(genex(p.second, nullptr, "", false));
    if (!set.empty()) text += "set_tests_properties(" + test_name(name) + " PROPERTIES " + set + ")\n";
    const std::string configs = get("__CONFIGURATIONS");
    if (!configs.empty()) {
      bool on = false;
      for (const std::string& c : split(configs)) on = on || upper(c) == upper(config_);
      if (!on) return "";  // one configuration is generated
    }
    return text;
  }

  void test_files() {
    for (const auto& dp : I_.dirs) {
      const Dir* d = dp.get();
      if (!tests_enabled(d)) continue;
      std::string text = "# written by nfcast-cmake: the tests of this directory\n";
      auto includes = d->props.find("TEST_INCLUDE_FILES");
      if (includes != d->props.end())
        for (const std::string& f : split(includes->second)) text += "include(" + test_word(f) + ")\n";
      for (const std::string& name : d->test_order) text += test_lines(d, name, d->tests.at(name));
      for (const Dir* sub : d->subdirs) text += "subdirs(" + test_word(relpath(d->binary, sub->binary)) + ")\n";
      files.push_back({d->binary + "/CTestTestfile.cmake", text});
    }
    if (I_.top_dir && tests_enabled(I_.top_dir) && !I_.find_target("test")) {
      custom_rule();
      const std::string util = "CMakeFiles/test.util";
      body_ += "build " + path_escape(util) + ": CUSTOM_COMMAND\n";
      body_ += "  COMMAND = " + value_escape("cd " + shell_word(top_bin_) + " && " +
                                             shell_word(topvar("CMAKE_CTEST_COMMAND").value_or("ctest")) + " --force-new-ctest-process") + "\n";
      body_ += "  DESC = Running tests...\n  pool = console\n";
      body_ += "build test: phony " + path_escape(util) + "\n";
    }
  }

  // The same steps as a script with the prefix left open, for "cmake --install [--prefix p] [--component c]" (which
  // builds nothing): NF_PREFIX and NF_COMPONENT come from the environment.
  void install_script(const std::string& prefix) {
    const std::string mark = "/__NF PREFIX__";  // the space has every word that holds it quoted
    std::vector<Step> steps;
    for (const auto& dp : I_.dirs)
      for (const InstallRule& r : dp->install)
        if (config_matches(r.configs)) install_steps(dp.get(), r, mark, steps);
    std::string text = "#!/bin/sh\n# written by nfcast-cmake: the install rules (nfcmake --install runs it)\n"
                       "cd \"$(dirname \"$0\")/..\" || exit 1\n"
                       "if [ -z \"${NF_PREFIX+x}\" ]; then NF_PREFIX=" + shell_word(prefix) + "; fi\n"
                       "want() { if [ -n \"$NF_COMPONENT\" ]; then [ \"$1\" = \"$NF_COMPONENT\" ]; else [ \"$2\" = 0 ]; fi; }\n";
    for (const Step& st : steps) {
      std::string cmd = st.cmd;
      for (std::size_t p; (p = cmd.find(mark)) != std::string::npos;) cmd.replace(p, mark.size(), "'\"$NF_PREFIX\"'");
      text += "if want " + shell_word(st.component) + (st.excluded ? " 1" : " 0") + "; then\n  { " + cmd + "; } || exit 1\nfi\n";
    }
    files.push_back({top_bin_ + "/CMakeFiles/nfcast_install.sh", text});
  }

  void all_and_default() {
    dir_all(I_.top_dir, true);
    body_ += "default all\n";
  }
};

}  // namespace

Result State::generate_ninja() {
  Result r;
  std::string text, error;
  Ninja gen(*impl_);
  if (!gen.run(text, error)) {
    r.status = Result::Failed;
    r.error = error;
    return r;
  }
#if defined(__unix__) || defined(__APPLE__)
  // as cmake: the binary directory is created by the generate step if it is not there
  const std::string& bin = impl_->top_dir->binary;
  for (std::size_t i = 1; i <= bin.size(); ++i) {
    if (i < bin.size() && bin[i] != '/') continue;
    std::string dir = bin.substr(0, i);
    struct stat st;
    if (stat(dir.c_str(), &st) != 0 && mkdir(dir.c_str(), 0777) != 0 && errno != EEXIST) {
      r.status = Result::Failed;
      r.error = "cannot create " + dir;
      return r;
    }
  }
#endif
  std::string path = impl_->top_dir->binary + "/build.ninja";
  std::ofstream f(path, std::ios::binary);
  if (!f || !(f << text)) {
    r.status = Result::Failed;
    r.error = "cannot write " + path;
    return r;
  }
  if (!gen.files.empty()) {  // the export files of install(EXPORT), under CMakeFiles/Export
#if defined(__unix__) || defined(__APPLE__)
    for (const std::string& dir : {impl_->top_dir->binary + "/CMakeFiles", impl_->top_dir->binary + "/CMakeFiles/Export"}) {
      struct stat st;
      if (stat(dir.c_str(), &st) != 0 && mkdir(dir.c_str(), 0777) != 0 && errno != EEXIST) {
        r.status = Result::Failed;
        r.error = "cannot create " + dir;
        return r;
      }
    }
#endif
    for (const auto& [file, content] : gen.files) {
      // file(GENERATE) may name directories that do not exist yet: create them, one level at a time
      for (std::size_t slash = file.find('/', 1); slash != std::string::npos; slash = file.find('/', slash + 1)) {
        struct stat st;
        std::string dir = file.substr(0, slash);
        if (stat(dir.c_str(), &st) != 0) mkdir(dir.c_str(), 0777);
      }
      {
        std::ifstream old(file, std::ios::binary);
        std::ostringstream was;
        if (old && was << old.rdbuf() && was.str() == content) continue;
      }
      std::ofstream g(file, std::ios::binary);
      if (!g || !(g << content)) {
        r.status = Result::Failed;
        r.error = "cannot write " + file;
        return r;
      }
    }
  }
  return r;
}

}  // namespace cmake
}  // namespace nfcast
