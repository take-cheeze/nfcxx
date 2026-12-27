#ifndef EDG_TIDY_CONFIG_H
#define EDG_TIDY_CONFIG_H

#include <string>
#include <vector>

namespace edgtidy {

struct CheckInfo {
  const char *name;
  int tier; /* 1 = fast raw-lexer, 2 = semantic EDG IL */
  bool supports_fix;
  const char *alias_of = nullptr; /* non-null if this check is an alias of another check */
};

const std::vector<CheckInfo> &all_checks();

class CheckFilter {
 public:
  CheckFilter() = default;
  void add_rules(const std::string &glob_list);
  bool is_enabled(const std::string &check_name, bool default_state = true) const;
  bool empty() const { return rules_.empty(); }
  /* The name to report `check` under: an alias of it, when only the alias was asked for. */
  std::string reported_name(const std::string &check) const;

 private:
  struct Rule {
    bool enable;
    std::string pattern;
  };
  std::vector<Rule> rules_;
};

struct ClangTidyConfig {
  std::string checks;
  std::string warnings_as_errors;
  std::string header_filter_regex;
  bool found = false;
};

/* Searches upward from `file_path` for `.clang-tidy` and parses it. */
ClangTidyConfig discover_clang_tidy_config(const std::string &file_path);

struct CompileCommand {
  std::string directory;
  std::string file;
  std::vector<std::string> args; /* extracted compiler flags (-I, -D, -std=, etc.) */
  bool found = false;
};

class CompileDatabase {
 public:
  bool load_from_path(const std::string &build_path);
  CompileCommand lookup(const std::string &file_path) const;
  bool loaded() const { return !entries_.empty(); }

 private:
  struct Entry {
    std::string directory;
    std::string file;
    std::string canonical_file;
    std::vector<std::string> raw_args;
  };
  std::vector<Entry> entries_;
};

/* Extract EDG-compatible flags (-I, -isystem, -D, -U, -std=, -x, -include) from
   GCC/Clang command-line arguments, resolving relative include dirs against `dir`. */
std::vector<std::string> extract_compiler_flags(const std::vector<std::string> &raw_args,
                                                const std::string &dir);

}  // namespace edgtidy

#endif  // EDG_TIDY_CONFIG_H
