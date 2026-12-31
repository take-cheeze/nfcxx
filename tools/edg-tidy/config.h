#ifndef EDG_TIDY_CONFIG_H
#define EDG_TIDY_CONFIG_H

#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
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
  /* Every enabled name one diagnostic of `check` is listed under, sorted, as clang-tidy joins them. */
  std::vector<std::string> reported_names(const std::string &check) const;

 private:
  bool evaluate(const std::string &check_name, bool default_state) const;

  struct Rule {
    bool enable;
    std::string pattern;
  };
  std::vector<Rule> rules_;
  /* is_enabled() answers, by default state: it is asked over and over. */
  mutable std::unordered_map<std::string, bool> answers_[2];
};

using CheckOptionMap = std::map<std::string, std::string>; /* "check.Option" -> value */

struct ClangTidyConfig {
  std::string checks;
  std::string warnings_as_errors;
  std::optional<std::string> header_filter;
  std::optional<std::string> exclude_header_filter;
  std::optional<std::string> format_style;
  std::optional<std::string> user;
  std::optional<bool> system_headers;
  std::optional<bool> use_color;
  bool inherit_parent = false;
  std::vector<std::string> extra_args, extra_args_before, removed_args;
  CheckOptionMap options;
  /* Where each `Checks` came from, outermost first (for --explain-config). */
  std::vector<std::pair<std::string, std::string>> check_sources;
  bool found = false;
};

/* Reads one YAML/JSON configuration; `source` names it in messages and in
   check_sources. An unknown key is an error when `strict`, else a warning. */
bool parse_clang_tidy_config(const std::string &text, const std::string &source, bool strict,
                             ClangTidyConfig &out, std::string &error);

/* Searches upward from `file_path` for `.clang-tidy`, following InheritParentConfig. */
ClangTidyConfig discover_clang_tidy_config(const std::string &file_path);

/* CheckOptions of the file being checked. A check reads its own option through
   these: they try the name it is reported under, its own name, then its
   aliases, so `alias.Option` works too. */
void set_check_options(const CheckOptionMap &options, const CheckFilter &filter);
const std::string *find_option(const std::string &check, const std::string &name);
std::string option_string(const std::string &check, const std::string &name, const std::string &def);
long long option_int(const std::string &check, const std::string &name, long long def);
bool option_bool(const std::string &check, const std::string &name, bool def);
/* A `;`- or `,`-separated value. */
std::vector<std::string> option_list(const std::string &check, const std::string &name,
                                     const std::string &def);

/* A `;`-separated value of `,`-separated records; the fields are trimmed. */
std::vector<std::vector<std::string>> option_records(const std::string &check, const std::string &name);

/* hasAnyName over a `;`-separated option: `::a::b` is the whole name, `b` any
   `b`. `qualified` has no leading `::`. */
bool names_any(const std::vector<std::string> &names, const std::string &qualified);

/* Whether a class written as `simple` is one of a StringLikeClasses-style list:
   the last part of an entry, or an alias of a standard string it names. */
bool names_class(const std::vector<std::string> &classes, const std::string &simple);

/* `name.option` as written, with no fallback between a check and its aliases:
   for an alias whose default differs from its check's. */
bool option_exact(const std::string &name, const std::string &option, bool def);

/* The options edg-tidy's own checks honour, with their defaults ("none": unset). */
struct KnownOption {
  const char *check;
  const char *name;
  const char *def;
};
const std::vector<KnownOption> &known_options();

struct CompileCommand {
  std::string directory;
  std::string file;
  std::vector<std::string> args; /* extracted compiler flags (-I, -D, -std=, etc.) */
  std::vector<std::string> raw;  /* the whole command line, as in the database */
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
