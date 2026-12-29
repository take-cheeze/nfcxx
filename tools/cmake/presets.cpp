#include "presets.hpp"

#include <sys/utsname.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <regex>
#include <set>
#include <sstream>

#include "../../lib/poly/nfcpoly.hpp"

namespace nfpresets {
namespace {

namespace fs = std::filesystem;
using nfcpoly::Json;

struct Entry {
  Json json;
  std::string file_dir;  // of the file that defines it (${fileDir})
};

struct Files {
  std::map<std::string, std::map<std::string, Entry>> presets;  // kind -> name -> preset
  std::map<std::string, std::vector<std::string>> order;        // kind -> names, as written
  std::set<std::string> read;

  void add(const fs::path& file) {
    const std::string path = fs::absolute(file).lexically_normal().string();
    if (!read.insert(path).second) return;
    std::ifstream f(path, std::ios::binary);
    if (!f) throw "cannot read " + path;
    std::ostringstream text;
    text << f.rdbuf();
    const Json root = Json::parse(text.str());
    const std::string dir = fs::path(path).parent_path().string();
    if (auto inc = root.find("include"))
      for (std::size_t i = 0; i < inc->size(); ++i) {
        const std::string one(inc->at(i).string());
        add(one.empty() || one[0] == '/' ? fs::path(one) : fs::path(dir) / one);
      }
    for (const char* kind : {"configure", "build", "test"}) {
      auto list = root.find(std::string(kind) + "Presets");
      if (!list) continue;
      for (std::size_t i = 0; i < list->size(); ++i) {
        const Json p = list->at(i);
        const std::string name(p.get("name").string());
        if (!presets[kind].emplace(name, Entry{p, dir}).second) throw "Duplicate preset: \"" + name + "\"";
        order[kind].push_back(name);
      }
    }
  }
};

Files read_files(const std::string& source_dir) {
  Files files;
  bool any = false;
  for (const char* name : {"CMakePresets.json", "CMakeUserPresets.json"}) {
    const fs::path p = fs::path(source_dir) / name;
    if (!fs::exists(p)) continue;
    any = true;
    files.add(p);
  }
  if (!any) throw "Could not read presets from " + source_dir + ": File not found: " + source_dir + "/CMakePresets.json";
  return files;
}

std::string scalar(const Json& v) {
  switch (v.type()) {
    case Json::Str: return std::string(v.string());
    case Json::True: return "TRUE";
    case Json::False: return "FALSE";
    case Json::Int: return std::to_string(v.integer());
    case Json::Num: return v.encode();
    default: return std::string();
  }
}

// A preset with what it inherits: members of the preset itself win, then those of the earlier parents.
struct Merged {
  std::map<std::string, std::pair<Json, std::string>> scalars;  // path -> {value, file dir}
  std::map<std::string, std::pair<Json, std::string>> cache, environment;
  std::pair<Json, std::string> condition;
  bool has_condition = false;

  void flatten(const std::string& prefix, const Json& v, const std::string& dir) {
    if (v.type() == Json::Obj) {
      for (const std::string& k : v.keys()) flatten(prefix + "/" + k, v.get(k), dir);
    } else
      scalars.emplace(prefix, std::make_pair(v, dir));
  }
};

void merge(const Files& files, const std::string& kind, const std::string& name, Merged& out, std::set<std::string>& seen) {
  const auto& all = files.presets.count(kind) ? files.presets.at(kind) : std::map<std::string, Entry>();
  auto it = all.find(name);
  if (it == all.end()) throw "No such " + kind + " preset: \"" + name + "\"";
  if (!seen.insert(name).second) return;
  const Json& p = it->second.json;
  const std::string& dir = it->second.file_dir;
  for (const std::string& key : p.keys()) {
    const Json v = p.get(key);
    if (key == "name" || key == "hidden" || key == "inherits" || key == "displayName" || key == "description" || key == "vendor") continue;
    if (key == "cacheVariables" || key == "environment") {
      auto& into = key == "cacheVariables" ? out.cache : out.environment;
      for (const std::string& k : v.keys()) into.emplace(k, std::make_pair(v.get(k), dir));
    } else if (key == "condition") {
      if (!out.has_condition) out.condition = {v, dir}, out.has_condition = true;
    } else
      out.flatten(key, v, dir);
  }
  if (auto parents = p.find("inherits")) {
    if (parents->type() == Json::Str) merge(files, kind, std::string(parents->string()), out, seen);
    else
      for (std::size_t i = 0; i < parents->size(); ++i) merge(files, kind, std::string(parents->at(i).string()), out, seen);
  }
}

struct Expander {
  std::string source_dir, name, generator;
  const Merged& merged;
  std::set<std::string> expanding;  // environment variables, against a cycle

  std::string expand(const std::string& s, const std::string& file_dir) {
    std::string out;
    for (std::size_t i = 0; i < s.size();) {
      if (s[i] != '$') {
        out += s[i++];
        continue;
      }
      const std::size_t open = s.find('{', i), close = open == std::string::npos ? std::string::npos : s.find('}', open);
      if (close == std::string::npos) {
        out += s[i++];
        continue;
      }
      const std::string ns = s.substr(i + 1, open - i - 1), key = s.substr(open + 1, close - open - 1);
      if (ns.empty()) {
        utsname u{};
        uname(&u);
        if (key == "sourceDir") out += source_dir;
        else if (key == "sourceParentDir") out += fs::path(source_dir).parent_path().string();
        else if (key == "sourceDirName") out += fs::path(source_dir).filename().string();
        else if (key == "presetName") out += name;
        else if (key == "generator") out += generator;
        else if (key == "hostSystemName") out += u.sysname;
        else if (key == "fileDir") out += file_dir;
        else if (key == "dollar") out += "$";
        else if (key == "pathListSep") out += ":";
        else throw "Invalid macro expansion \"${" + key + "}\" in preset \"" + name + "\"";
      } else if (ns == "env" || ns == "penv") {
        auto it = merged.environment.find(key);
        if (ns == "env" && it != merged.environment.end() && !it->second.first.is_null()) {
          if (!expanding.insert(key).second) throw "Cyclic preset environment variable: " + key;
          out += expand(scalar(it->second.first), it->second.second);
          expanding.erase(key);
        } else if (const char* e = std::getenv(key.c_str()))
          out += e;
      } else {
        out += s.substr(i, close + 1 - i);  // $vendor{...} and the like
      }
      i = close + 1;
    }
    return out;
  }

  bool condition(const Json& c, const std::string& dir) {
    if (c.type() == Json::True || c.is_null()) return true;
    if (c.type() == Json::False) return false;
    const std::string type(c.get("type").string());
    auto text = [&](const char* k) { return expand(std::string(c.get(k).string()), dir); };
    if (type == "const") return c.get("value").boolean();
    if (type == "equals" || type == "notEquals") return (text("lhs") == text("rhs")) == (type == "equals");
    if (type == "inList" || type == "notInList") {
      const std::string s = text("string");
      const Json list = c.get("list");
      bool in = false;
      for (std::size_t i = 0; i < list.size(); ++i) in = in || expand(std::string(list.at(i).string()), dir) == s;
      return in == (type == "inList");
    }
    if (type == "matches" || type == "notMatches")
      return std::regex_search(text("string"), std::regex(text("regex"), std::regex::ECMAScript)) == (type == "matches");
    if (type == "not") return !condition(c.get("condition"), dir);
    if (type == "anyOf" || type == "allOf") {
      const Json list = c.get("conditions");
      for (std::size_t i = 0; i < list.size(); ++i)
        if (condition(list.at(i), dir) == (type == "anyOf")) return type == "anyOf";
      return type == "allOf";
    }
    throw "Invalid preset condition type: " + type;
  }
};

Preset resolve(const Files& files, const std::string& source_dir, const std::string& kind, const std::string& name, bool& enabled) {
  Merged m;
  std::set<std::string> seen;
  merge(files, kind, name, m, seen);
  // a build or test preset takes its configure preset's environment, unless it says not to
  auto text = [&](const char* k) {
    auto it = m.scalars.find(k);
    return it == m.scalars.end() ? std::string() : scalar(it->second.first);
  };
  Preset out;
  std::string generator = text("generator");
  if (kind != "configure" && !text("configurePreset").empty()) {
    bool on = true;
    const Preset from = resolve(files, source_dir, "configure", text("configurePreset"), on);
    generator = from.get("generator");
    if (text("inheritConfigureEnvironment") != "FALSE") out.environment = from.environment;
    if (const std::string b = from.get("binaryDir"); !b.empty()) out.values["binaryDir"] = b;
  }
  Expander x{source_dir, name, generator, m, {}};
  for (const auto& [path, v] : m.scalars) {
    std::string value;
    if (v.first.type() == Json::Arr)
      for (std::size_t i = 0; i < v.first.size(); ++i) value += (i ? ";" : "") + x.expand(scalar(v.first.at(i)), v.second);
    else
      value = x.expand(scalar(v.first), v.second);
    out.values[path] = value;
  }
  for (const auto& [k, v] : m.cache) {
    if (v.first.is_null()) continue;
    std::string type, value;
    if (v.first.type() == Json::Obj) {
      if (auto t = v.first.find("type")) type = scalar(*t);
      value = x.expand(scalar(v.first.get("value")), v.second);
    } else {
      value = x.expand(scalar(v.first), v.second);
      if (v.first.type() == Json::True || v.first.type() == Json::False) type = "BOOL";
    }
    out.cache[k] = {type, value};
  }
  for (const auto& [k, v] : m.environment)
    if (!v.first.is_null()) out.environment[k] = x.expand("$env{" + k + "}", v.second);
  enabled = !m.has_condition || x.condition(m.condition.first, m.condition.second);
  return out;
}

bool hidden(const Json& p) {
  auto h = p.find("hidden");
  return h && h->type() == Json::True;
}

}  // namespace

Preset load(const std::string& source_dir, const std::string& kind, const std::string& name) {
  bool is_hidden = false, enabled = true;
  Preset p;
  try {
    const Files files = read_files(source_dir);
    is_hidden = files.presets.count(kind) && files.presets.at(kind).count(name) && hidden(files.presets.at(kind).at(name).json);
    if (!is_hidden) p = resolve(files, source_dir, kind, name, enabled);
  } catch (const std::string& why) {
    throw "Could not read presets from " + source_dir + ": " + why;
  } catch (const std::exception& e) {
    throw "Could not read presets from " + source_dir + ": " + e.what();
  }
  // as cmake words them; it lists the presets there are after the first
  if (is_hidden) {
    std::string there = "Cannot use hidden preset in " + source_dir + ": \"" + name + "\"";
    throw Unusable{there, true};
  }
  if (!enabled) throw std::string("Could not use disabled preset \"" + name + "\"");
  return p;
}

std::vector<std::pair<std::string, std::string>> list(const std::string& source_dir, const std::string& kind) {
  try {
    const Files files = read_files(source_dir);
    std::vector<std::pair<std::string, std::string>> out;
    if (!files.order.count(kind)) return out;
    for (const std::string& name : files.order.at(kind)) {
      const Json& p = files.presets.at(kind).at(name).json;
      if (hidden(p)) continue;
      bool enabled = true;
      resolve(files, source_dir, kind, name, enabled);
      if (!enabled) continue;
      auto shown = p.find("displayName");
      out.push_back({name, shown ? std::string(shown->string()) : std::string()});
    }
    return out;
  } catch (const std::exception& e) {
    throw std::string("Could not read presets from " + source_dir + ": " + e.what());
  }
}

}  // namespace nfpresets
