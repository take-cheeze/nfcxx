// mrbgem layers of mrbbc_lower (docs/notes/mrbbc-pathb.md, "mrbgem layers"): which builtin methods and classes a program
// loses when a gem of mruby's is left out of its build (--without-gem, --gems). The runtime implements the builtins of every
// gem; a removed gem's methods are hidden by a guard at each send site of their names (mrbbc_gem_guard: NoMethodError
// unless the program defines the method), and its classes by the static tables of mrbbc_gem_tables (NameError unless the
// program defines the constant). The table (mrbbc_gem_layers.inc) is generated from the pinned mruby by gen_gem_layers.rb.
#ifndef NFCXX_MRBBC_GEMS_HPP
#define NFCXX_MRBBC_GEMS_HPP

#include <cstring>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace mrbbc {
namespace gem_table {
struct GemSpec { const char *name, *deps; };
struct GemMethod { int gem; const char *owner, *name; bool singleton; };
struct GemClass { int gem; const char *name; };
struct GemAncestors { const char *owner; bool module; const char *chain; };
#include "mrbbc_gem_layers.inc"
}  // namespace gem_table

class GemLayers {
 public:
  // only: the gems of the build (with their dependencies), or every gem when only_set is false; without: gems taken out
  // (with the gems that depend on them). A name may leave out the "mruby-" prefix. An unknown name is a runtime_error.
  GemLayers(const std::vector<std::string> &only, bool only_set, const std::vector<std::string> &without) {
    using namespace gem_table;
    const std::size_t n = sizeof kGemSpecs / sizeof kGemSpecs[0];
    enabled_.assign(n, !only_set);
    std::vector<std::vector<std::size_t>> deps(n);
    for (std::size_t g = 0; g < n; ++g) {
      std::istringstream in(kGemSpecs[g].deps);
      std::string d;
      while (in >> d) deps[g].push_back(index_of(d));
    }
    std::vector<std::size_t> work;
    for (const std::string &name : only) work.push_back(index_of(name));
    while (!work.empty()) {
      const std::size_t g = work.back();
      work.pop_back();
      if (enabled_[g]) continue;
      enabled_[g] = true;
      for (std::size_t d : deps[g]) work.push_back(d);
    }
    for (const std::string &name : without) enabled_[index_of(name)] = false;
    for (bool changed = true; changed;) {  // a gem whose dependency is out is out too
      changed = false;
      for (std::size_t g = 0; g < n; ++g) {
        if (!enabled_[g]) continue;
        for (std::size_t d : deps[g]) {
          if (!enabled_[d]) { enabled_[g] = false; changed = true; break; }
        }
      }
    }
    for (std::size_t g = 0; g < n; ++g) any_removed_ = any_removed_ || !enabled_[g];
    if (!any_removed_) return;
    for (const GemMethod &m : kGemMethods) {
      Providers &p = providers_[key(m.owner, m.name, m.singleton)];
      if (m.gem < 0 || enabled_[static_cast<std::size_t>(m.gem)]) p.enabled = true;
      else { p.removed = true; candidates_.insert(m.name); }
    }
    std::map<std::string, std::pair<bool, bool>> defined;  // class -> (defined by a kept gem, by a removed gem)
    for (const GemClass &c : kGemClasses) {
      auto &d = defined[c.name];
      (enabled_[static_cast<std::size_t>(c.gem)] ? d.first : d.second) = true;
    }
    for (const auto &d : defined) {
      if (d.second.second && !d.second.first) hidden_classes_.push_back(d.first);
    }
  }

  bool enabled(const std::string &name) const { return enabled_[index_of(name)]; }
  bool any_removed() const { return any_removed_; }
  // The classes the build lacks: their constants are hidden (NameError) unless the program defines them.
  const std::vector<std::string> &hidden_classes() const { return hidden_classes_; }
  // The gems of the build, for --list-gems: "name" or "-name" for a removed one.
  std::vector<std::string> listing() const {
    std::vector<std::string> out;
    for (std::size_t g = 0; g < enabled_.size(); ++g)
      out.push_back(std::string(enabled_[g] ? "" : "-") + gem_table::kGemSpecs[g].name);
    return out;
  }

  // The receivers that lose the method name: the builtin classes whose instances (a name "C") or the class itself (a name
  // "C.", its singleton methods) find the name only in removed gems, along their ancestors, space-separated. "" when the
  // name is not a removed gem's anywhere (the send site needs no guard).
  const std::string &tokens(const std::string &name) const {
    auto hit = tokens_.find(name);
    if (hit != tokens_.end()) return hit->second;
    std::string out;
    if (candidates_.count(name) != 0) {
      for (const gem_table::GemAncestors &a : gem_table::kGemAncestors) {
        if (resolves_removed(instance_chain(a.owner), name)) out += std::string(out.empty() ? "" : " ") + a.owner;
        if (resolves_removed(singleton_chain(a.owner), name)) out += std::string(out.empty() ? "" : " ") + a.owner + ".";
      }
    }
    return tokens_[name] = out;
  }

 private:
  struct Providers { bool enabled = false, removed = false; };

  static std::size_t index_of(const std::string &name) {
    using namespace gem_table;
    const std::string full = name.compare(0, 6, "mruby-") == 0 ? name : "mruby-" + name;
    for (std::size_t g = 0; g < sizeof kGemSpecs / sizeof kGemSpecs[0]; ++g) {
      if (full == kGemSpecs[g].name) return g;
    }
    throw std::runtime_error("unknown mrbgem '" + name + "' (--list-gems lists them)");
  }
  static std::string key(const std::string &owner, const std::string &name, bool singleton) {
    return owner + (singleton ? "." : "#") + name;
  }
  static const gem_table::GemAncestors *ancestors(const std::string &owner) {
    for (const gem_table::GemAncestors &a : gem_table::kGemAncestors) {
      if (owner == a.owner) return &a;
    }
    return nullptr;
  }
  // the classes (or modules) an instance's lookup visits, as "C" entries (instance methods)
  static std::vector<std::string> instance_chain(const std::string &owner) {
    std::vector<std::string> out;
    const gem_table::GemAncestors *a = ancestors(owner);
    std::istringstream in(a != nullptr ? a->chain : owner.c_str());
    std::string c;
    while (in >> c) out.push_back(c);
    return out;
  }
  // a class's own lookup: the singleton methods ("C." entries) of it and of its superclasses (not of modules), then Class's
  // instance methods; a module's: its own, then Module's
  static std::vector<std::string> singleton_chain(const std::string &owner) {
    std::vector<std::string> out;
    const gem_table::GemAncestors *a = ancestors(owner);
    const bool module = a != nullptr && a->module;
    for (const std::string &c : instance_chain(owner)) {
      const gem_table::GemAncestors *ca = ancestors(c);
      if (c == owner || (!module && !(ca != nullptr && ca->module))) out.push_back(c + ".");
      if (module) break;
    }
    for (const std::string &c : instance_chain(module ? "Module" : "Class")) out.push_back(c);
    return out;
  }
  bool resolves_removed(const std::vector<std::string> &chain, const std::string &name) const {
    bool removed = false;
    for (const std::string &c : chain) {
      const bool singleton = c.back() == '.';
      auto p = providers_.find(key(singleton ? c.substr(0, c.size() - 1) : c, name, singleton));
      if (p == providers_.end()) continue;
      if (p->second.enabled) return false;
      removed = removed || p->second.removed;
    }
    return removed;
  }

  std::vector<bool> enabled_;
  bool any_removed_ = false;
  std::map<std::string, Providers> providers_;
  std::set<std::string> candidates_;
  std::vector<std::string> hidden_classes_;
  mutable std::map<std::string, std::string> tokens_;
};

}  // namespace mrbbc

#endif  // NFCXX_MRBBC_GEMS_HPP
