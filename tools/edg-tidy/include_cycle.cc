#include "include_cycle.h"

#include <climits>
#include <cstdlib>
#include <fstream>
#include <map>
#include <regex>
#include <set>
#include <sstream>

#include <sys/stat.h>

namespace edgtidy {
namespace {

std::string resolved_path(const std::string &p) {
  char buf[PATH_MAX];
  return realpath(p.c_str(), buf) != nullptr ? std::string(buf) : p;
}

bool is_regular_file(const std::string &p) {
  struct stat st;
  return stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

/* The 1-based column of the name in the #include on line `line` of `path`, 0
   if that line is not one. */
uint32_t name_column(std::map<std::string, std::vector<std::string>> &files, const std::string &path,
                     uint32_t line) {
  auto it = files.find(path);
  if (it == files.end()) {
    std::ifstream in(path, std::ios::binary);
    std::vector<std::string> lines;
    for (std::string l; std::getline(in, l);) lines.push_back(l);
    it = files.emplace(path, std::move(lines)).first;
  }
  if (line == 0 || line > it->second.size()) return 0;
  static const std::regex directive(R"(^[ \t]*#[ \t]*(include_next|include|import)([ \t]|/\*[^*]*\*/)*)");
  std::smatch m;
  if (!std::regex_search(it->second[line - 1], m, directive)) return 0;
  return static_cast<uint32_t>(m.length(0)) + 1;
}

}  // namespace

std::vector<IncludeCycle> find_include_cycles(const std::string &preprocessed, const std::string &main_file,
                                              const std::vector<std::string> &user_dirs,
                                              const std::vector<std::string> &system_dirs,
                                              const std::string &ignored) {
  std::vector<std::regex> ignore;
  std::istringstream list(ignored);
  for (std::string item; std::getline(list, item, ';');) {
    if (item.empty()) continue;
    try {
      ignore.emplace_back(item, std::regex::extended);
    } catch (const std::regex_error &) {
    }
  }

  struct File {
    std::string path;
    uint32_t line;
    bool system;
  };
  std::vector<File> stack = {{resolved_path(main_file), 1, false}};
  std::vector<IncludeCycle> found;
  std::set<std::pair<std::string, uint32_t>> seen;
  std::map<std::string, std::vector<std::string>> files;

  auto resolve = [&](const std::string &name, bool quoted) -> std::string {
    if (!name.empty() && name[0] == '/') return is_regular_file(name) ? resolved_path(name) : "";
    if (quoted) {
      const std::string &from = stack.back().path;
      const std::string next_to = from.substr(0, from.find_last_of('/') + 1) + name;
      if (is_regular_file(next_to)) return resolved_path(next_to);
    }
    for (const auto *dirs : {&user_dirs, &system_dirs}) {
      for (const auto &d : *dirs) {
        if (is_regular_file(d + "/" + name)) return resolved_path(d + "/" + name);
      }
    }
    return "";
  };

  auto directive = [&](const std::string &text) {
    const size_t open = text.find_first_of("\"<");
    if (open == std::string::npos || stack.back().system) return;
    const bool quoted = text[open] == '"';
    const size_t close = text.find(quoted ? '"' : '>', open + 1);
    if (close == std::string::npos) return;
    const std::string name = text.substr(open + 1, close - open - 1);
    const std::string target = resolve(name, quoted);
    size_t at = stack.size();
    while (at > 0 && stack[at - 1].path != target) --at;
    if (at == 0) return;
    --at;
    for (const auto &r : ignore) {
      if (std::regex_search(target, r)) return;
    }
    const File &from = stack.back();
    if (!seen.insert({from.path, from.line}).second) return;
    IncludeCycle c;
    c.path = from.path;
    c.line = from.line;
    c.col = name_column(files, from.path, from.line);
    if (c.col == 0) return;
    const std::string base = name.substr(name.find_last_of('/') + 1);
    if (at + 1 == stack.size()) {
      c.message = "direct self-inclusion of header file '" + base + "'";
    } else {
      c.message = "circular header file dependency detected while including '" + base +
                  "', please check the include path";
      for (size_t i = at; at > 0 && i < stack.size(); ++i) c.from_main |= stack[i - 1].path == stack[0].path;
    }
    found.push_back(c);
  };

  std::istringstream in(preprocessed);
  for (std::string line; std::getline(in, line);) {
    if (line.size() > 2 && line[0] == '#' && line[1] == ' ' && line[2] >= '0' && line[2] <= '9') {
      /* A line marker: # line "file" flags. */
      const size_t open = line.find('"'), close = line.rfind('"');
      if (open == std::string::npos || close <= open) continue;
      const uint32_t number = static_cast<uint32_t>(std::strtoul(line.c_str() + 2, nullptr, 10));
      bool enter = false, leave = false, system = false;
      std::istringstream flags(line.substr(close + 1));
      for (int f; flags >> f;) {
        enter |= f == 1;
        leave |= f == 2;
        system |= f == 3;
      }
      if (enter) {
        std::string path;
        for (size_t i = open + 1; i < close; ++i) {
          if (line[i] == '\\' && i + 1 < close) ++i;
          path += line[i];
        }
        stack.push_back({resolved_path(path), number, system});
      } else {
        if (leave && stack.size() > 1) stack.pop_back();
        stack.back().line = number;
        stack.back().system = system;
      }
      continue;
    }
    if (line.rfind("#include", 0) == 0 || line.rfind("#import", 0) == 0) directive(line);
    ++stack.back().line;
  }
  return found;
}

}  // namespace edgtidy
