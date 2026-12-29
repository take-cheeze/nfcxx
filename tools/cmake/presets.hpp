// CMakePresets.json and CMakeUserPresets.json (cmake-presets(7)): the configure, build and test presets of a source
// directory, with "include", "inherits", "hidden", "condition" and the ${...}, $env{} and $penv{} macros.
#pragma once
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace nfpresets {

// One resolved preset. The values have their macros expanded.
struct Preset {
  // every other member by its path, "output/outputOnFailure"; an array's elements are joined with ';'
  std::map<std::string, std::string> values;
  std::map<std::string, std::pair<std::string, std::string>> cache;  // cacheVariables: name -> {type, value}
  std::map<std::string, std::string> environment;                    // to set (the build or test preset's included)

  std::string get(const std::string& path) const {
    auto it = values.find(path);
    return it == values.end() ? std::string() : it->second;
  }
};

// A preset that exists and cannot be used (a hidden one).
struct Unusable {
  std::string message;
  bool list_presets = false;
};

// KIND: "configure", "build" or "test". Throws std::string (or Unusable) with what is wrong.
Preset load(const std::string& source_dir, const std::string& kind, const std::string& name);
// The names and display names of the presets of KIND that can be used.
std::vector<std::pair<std::string, std::string>> list(const std::string& source_dir, const std::string& kind);

}  // namespace nfpresets
