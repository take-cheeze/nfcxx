// nfcast-cmake internals: the parsed code and its IR, the variable layers, the frames and tasks, the dependency window,
// the property stores.
#pragma once
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>
#include "nfcast_cmake_regex.hpp"

#include "nfcast_cmake.hpp"

namespace nfcast {
namespace cmake {

// ---- code ------------------------------------------------------------------------------------------------------
struct Arg {
  enum Kind : unsigned char { Unquoted, Quoted, Bracket } kind = Unquoted;
  std::string text;
  Arg() = default;
  Arg(Kind k, std::string t) : kind(k), text(std::move(t)) {}  // raw: escapes and variable references not yet evaluated (Bracket: the final text)
  // IR, filled by parse(): the variables the argument references by a literal name (${X}, $CACHE{X}); dyn when a name
  // is itself computed (${a_${b}}), env when it reads $ENV{...}.
  std::vector<std::string> refs;
  bool dyn = false, env = false;
};

struct Cmd {
  std::string name;  // lower case
  std::string orig;  // as written
  std::string shown;  // the name messages give, if not orig (a command of a script a builtin wrote)
  std::vector<Arg> args;
  int line = 0;
  // Flow control, resolved by the parser: if/elseif/else -> the next branch of the chain; foreach/while/function/macro/
  // block -> the closing command; a closing command -> its opener.
  int match = -1;
  int end = -1;  // if/elseif/else: the endif
};

struct Code {
  std::string file;  // as reported in messages
  std::vector<Cmd> cmds;
};
using CodeP = std::shared_ptr<const Code>;

// Parses SRC. False with ERR ("file:line: message") on a syntax error or an unbalanced block.
bool parse(const std::string& src, const std::string& file, Code& out, std::string& err);
// Only an argument list, for State::expand and the nfcpoly fallback: true when SRC is not a command sequence.
bool parse_args(const std::string& src, std::vector<Arg>& out);
// Fills the IR fields of the arguments (refs, dyn, env).
void lower_args(std::vector<Arg>& args);

// ---- the dependency IR (nfcast_cmake_graph.cpp) ------------------------------------------------------------------
// What a command reads and writes. Var and Fn names: "" is any name, "PFX*" every name that starts with PFX. File: an
// absolute path, which also stands for everything under it ("" is any file). Out is what the task prints, Ctl whether it
// goes on (a command that may fail writes it, a command with a visible effect reads it), Props every property, target,
// directory and policy, Env the environment.
struct Res {
  enum Kind : unsigned char { Var, File, Env, Out, Ctl, Props, Fn } kind;
  std::string name;
};

struct Effects {
  // Atomic: runs at once when its inputs are ready. Process: execute_process, whose processes run between its start and
  // its commit. Control: moves the task's frames (if, foreach, a function call, include...): the task runs it itself.
  // Barrier: unknown effects, runs when nothing is pending.
  enum Kind : unsigned char { Atomic, Process, Control, Barrier } kind = Atomic;
  std::vector<Res> reads, writes;
  std::vector<Res> run_reads, run_writes;  // Process: what its processes touch while they run (part of reads/writes)
  bool may_fail = false;
  bool approx = false;  // Process: its arguments were not known, the sets are wildcards (refined when it starts)
};

// ---- variables ---------------------------------------------------------------------------------------------------
struct LiveVar {
  std::function<std::string()> get;
  std::function<void(const std::string&)> set;
};

struct Slot {
  // Gone: frozen as not defined in an overlay (the cache does not show through either)
  enum Kind : unsigned char { Value, Unset, Live, Gone } kind = Value;
  std::string v;
  std::shared_ptr<LiveVar> live;
};

struct Scope;
using ScopeP = std::shared_ptr<Scope>;

struct Scope {
  std::unordered_map<std::string, Slot> vars;
  ScopeP parent;
  // A deferred command's view of its frame's layer (the parent): vars holds the values it read that were final when it
  // was deferred, frozen, so the task may go on and change them. Writes go through to the parent.
  bool overlay = false;
  TaskId owner = 0;  // the task whose frames write this layer (0: the top scope, written by anyone)
  // The bottom layers of async tasks started over this layer or one above it: they must keep seeing the values they
  // started with (Impl::write).
  std::vector<std::weak_ptr<Scope>> snapshots;
  // A layer that sees through this one: lookups stop at a defined slot.
  const Slot* find(const std::string& name) const {
    for (const Scope* s = this; s; s = s->parent.get()) {
      auto it = s->vars.find(name);
      if (it != s->vars.end()) return &it->second;
    }
    return nullptr;
  }
};

// ---- properties --------------------------------------------------------------------------------------------------
using Props = std::map<std::string, std::string>;

struct PropDef {
  bool inherited = false;
  std::string brief, full, init_var;
};

struct Target;

// add_custom_command() / add_custom_target(): what a custom step runs (generate_ninja writes it as a build edge).
struct CustomCmd {
  std::vector<std::string> outputs, deps, byproducts;
  std::vector<std::vector<std::string>> commands;
  std::string wd, comment;
  std::string when;  // a target's PRE_BUILD, PRE_LINK or POST_BUILD; empty for OUTPUT steps and add_custom_target
};

// install(): one file, program, directory or target artifact to install (generate_ninja writes its steps).
struct InstallRule {
  std::string kind;      // TARGET (item: target name), FILE, PROGRAM, DIRECTORY (item: absolute source path)
  std::string item;
  std::string artifact;  // TARGET: RUNTIME, LIBRARY, ARCHIVE, PUBLIC_HEADER or PRIVATE_HEADER
  std::string destination;  // as given: absolute, or relative to CMAKE_INSTALL_PREFIX
  std::vector<std::string> permissions;  // PERMISSIONS (empty: the default of the kind)
  std::vector<std::string> configs;      // CONFIGURATIONS (empty: all)
  std::string component = "Unspecified";
  bool exclude_from_all = false, optional = false, source_permissions = false;
  std::string export_name;     // TARGET: install(TARGETS ... EXPORT name)
  std::string export_namespace, export_file;  // EXPORT: install(EXPORT name NAMESPACE ns FILE f)
  std::string rename;  // FILES, PROGRAMS: RENAME name (one file only): the installed name
  bool files_matching = false;                 // DIRECTORY FILES_MATCHING: only the files of the PATTERNs
  std::vector<std::string> include_patterns, exclude_patterns;  // (PATTERN p, PATTERN p EXCLUDE)
  std::vector<std::string> include_regexes, exclude_regexes;    // (REGEX r, REGEX r EXCLUDE): against the file's path
  std::string unsupported;  // a form the generator does not write: generate_ninja fails with this message
  std::string code;  // CODE: the script text, written to item (the script file) at generate; SCRIPT: empty
};

struct Dir {
  std::string source, binary;  // absolute
  Dir* parent = nullptr;
  Props props;
  std::vector<Dir*> subdirs;
  std::vector<Target*> targets;
  std::map<std::string, Props> sources;  // absolute path -> properties
  std::map<std::string, Props> tests;
  std::vector<std::string> test_order;  // the names, as add_test() added them
  std::vector<CustomCmd> custom;  // add_custom_command(OUTPUT ...)
  std::vector<InstallRule> install;  // install()
  ScopeP scope;  // the directory's variable layer
};

struct Target {
  std::string name;
  std::string type;  // EXECUTABLE, STATIC_LIBRARY, ..., UTILITY
  Dir* dir = nullptr;
  Props props;
  bool imported = false;
  std::string alias_of;
  std::vector<CustomCmd> custom;  // add_custom_target(), and add_custom_command(TARGET ...)
};

// The file of an imported target for a build of CONFIG (CMAKE_BUILD_TYPE, may be empty), as CMake picks it: the
// configurations MAP_IMPORTED_CONFIG_<CONFIG> names, else CONFIG's own, else the unsuffixed property, else any of
// IMPORTED_CONFIGURATIONS (a package installed by CMake sets only the suffixed ones).
inline std::string imported_location(const Target& tg, std::string config) {
  auto upper_of = [](std::string s) {
    for (char& c : s)
      if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return s;
  };
  auto prop = [&](const std::string& name) {
    auto it = tg.props.find(name);
    return it == tg.props.end() ? std::string() : it->second;
  };
  auto of = [&](const std::string& c) { return prop("IMPORTED_LOCATION_" + (c.empty() ? std::string("NOCONFIG") : upper_of(c))); };
  config = upper_of(config);
  if (const std::string mapped = prop("MAP_IMPORTED_CONFIG_" + config); !mapped.empty()) {
    for (const std::string& c : State::split_list(mapped, true))
      if (const std::string at = c.empty() ? prop("IMPORTED_LOCATION") : of(c); !at.empty()) return at;
    return std::string();
  }
  if (const std::string at = of(config); !at.empty()) return at;
  if (const std::string at = prop("IMPORTED_LOCATION"); !at.empty()) return at;
  for (const std::string& c : State::split_list(prop("IMPORTED_CONFIGURATIONS")))
    if (const std::string at = of(c); !at.empty()) return at;
  return std::string();
}

struct CacheEntry {
  std::string value, type, doc;
  Props props;
};

// ---- functions -----------------------------------------------------------------------------------------------------
struct Function {
  std::string name;  // as defined
  CodeP code;
  int begin = 0, end = 0;  // the body: cmds[begin, end)
  std::vector<std::string> params;
  bool macro = false;
};

// ---- frames and tasks --------------------------------------------------------------------------------------------
struct Loop {
  bool is_while = false;
  int start = 0;  // the foreach/while command
  int end = 0;    // its endforeach/endwhile
  std::vector<std::string> names;
  std::vector<std::string> items;  // plain foreach: the items
  std::size_t index = 0, count = 0;
  bool zip = false;
  std::vector<std::vector<std::string>> zip_lists;
  // the loop variables' slots in the frame's layer before the loop (restored after it, CMP0124)
  std::vector<std::pair<std::string, std::optional<Slot>>> saved;
};

struct Frame {
  // Region: the bottom frame of a task that runs a deferred part of another task (a block of commands or one call).
  enum Kind : unsigned char { File, Include, Directory, Function, Macro, Block, Eval, Region } kind = File;
  CodeP code;
  int pc = 0, end = 0;
  ScopeP scope;
  Dir* dir = nullptr;
  std::vector<Loop> loops;
  std::string fn_name;
  std::vector<std::string> block_propagate;  // block(PROPAGATE ...)
  bool block_vars = true;                     // block(SCOPE_FOR VARIABLES): false when only POLICIES
  // Include / Directory / File: the list-file variables to restore when the frame ends
  std::vector<std::pair<std::string, std::optional<Slot>>> restore;
  int call_line = 0;  // the line of the command that pushed this frame, in the frame below
  std::string call_at;  // where() of that command, for a message's call stack (empty: no entry)
};

struct Proc;  // a running execute_process (nfcast_cmake_proc.cpp)

struct ExpandedArg {
  std::string v;
  bool quoted;  // a quoted or bracket argument (if(): not dereferenced, not a keyword)
};

// A command of a task that did not run in program order: it waits for the entries it depends on, runs, and commits.
struct Entry {
  std::uint64_t seq = 0;  // program order within the task
  TaskId task = 0;
  enum Kind : unsigned char { Atomic, Process, Region, Error } kind = Atomic;
  enum St : unsigned char { Waiting, Running, Ran } st = Waiting;
  Effects fx;
  std::set<std::string> frozen;                   // variables read through the overlay (no write-after-read edge)
  std::vector<std::uint64_t> start_preds, preds;  // the entries before it that it must wait for (to start, to commit)
  CodeP code;                                     // the command (Region: the block's first command, or the call)
  int idx = -1;
  int region_end = -1;  // Region over a block: its last command; -1 for a call
  ScopeP scope;         // the frame's layer, or an overlay over it
  Dir* dir = nullptr;
  std::string fn_name;
  std::string at, stack;  // where it is ("file:line (command)") and the call stack lines below it
  std::vector<std::optional<std::vector<ExpandedArg>>> pre;  // per argument: its value, when it was known at issue
  std::unique_ptr<Proc> proc;
  TaskId child = 0;
  bool failed = false, emitted = false;
  std::string error;
  Entry();
  ~Entry();
};

struct Task {
  TaskId id = 0;
  std::string name;
  std::vector<Frame> frames;
  // Blocked: the next command waits for entries of the window (or the frames ended and the window has not drained).
  enum St : unsigned char { Ready, Blocked, WaitHost, Done, Failed } st = Ready;
  std::vector<std::pair<std::string, std::optional<std::string>>> outbox;  // to the caller: PARENT_SCOPE, PROPAGATE
  std::string error;
  bool send_error = false;  // message(SEND_ERROR) ran: the task ends Failed
  std::string host_error;   // State::fail on a host-suspended task
  ScopeP bottom;            // the task's own bottom layer (spawn); null when it runs in the top scope
  CodeP cur_code;           // the command being run, for messages
  int cur_idx = -1;
  // ---- the dependency window ----
  std::vector<std::unique_ptr<Entry>> window;  // in program order
  std::uint64_t next_seq = 1;
  bool front_done = false;  // the frames ended (or a failure stopped them): the task ends when the window drains
  bool failing = false;
  bool advancing = false, advance_again = false;
  const void* wait_key = nullptr;  // the command the task last waited at (one Wait event per wait)
  int base_depth = 0;              // a region: the frames of the tasks below it, for the recursion limit
  TaskId parent = 0;  // a region: the task and the entry it runs
  std::uint64_t parent_seq = 0;
  std::string outer_stack;                   // a region: the call stack lines below it
  const std::string* stack_override = nullptr;  // a deferred command running: its call stack lines
  Task();
  ~Task();
};

// ---- the interpreter -----------------------------------------------------------------------------------------------
struct Impl;
using Builtin = void (*)(Impl& I, Task& t, const Cmd& c, std::vector<std::string>& args);

// Raised by a built-in: the task fails with this message (at the command being run).
struct CmdError {
  std::string msg;
};

struct Impl {
  State* st = nullptr;
  ScopeP top;
  Dir* top_dir = nullptr;
  std::vector<std::unique_ptr<Dir>> dirs;
  std::map<std::string, std::unique_ptr<Target>> targets;
  std::vector<Target*> target_order;
  std::map<std::string, CacheEntry> cache;
  Props global_props;
  std::map<std::string, Props> install_props;
  std::map<std::pair<int, std::string>, PropDef> prop_defs;  // (PropScope, name)
  std::unordered_map<std::string, Function> functions;       // lower-case name
  std::unordered_map<std::string, Builtin> builtins;
  std::unordered_map<std::string, Command> host_cmds;
  std::map<std::string, std::string> policies;
  struct PolicyScope {  // what cmake_policy(PUSH) keeps
    std::map<std::string, std::string> set;
    std::optional<std::string> version, cmp0128;
  };
  std::vector<PolicyScope> policy_stack;
  // export(TARGETS ... NAMESPACE ns FILE f): the build-tree export file, written at generation
  struct BuildExport {
    std::string file, ns;
    std::vector<std::string> targets;
    std::string set;  // export(EXPORT <set>): the targets of the install(TARGETS ... EXPORT <set>) rules
  };
  std::vector<BuildExport> build_exports;
  // file(GENERATE OUTPUT f CONTENT|INPUT ...): the text (genex not yet expanded), written at generation
  struct GeneratedFile {
    std::string file, content;
  };
  std::vector<GeneratedFile> generated_files;
  std::set<std::string> include_guards;  // include_guard(): the scopes already entered (file, directory or global)
  std::map<TaskId, std::unique_ptr<Task>> tasks;
  std::deque<TaskId> ready;
  std::vector<TaskId> reap;  // ended region tasks to delete once no command of theirs is running
  TaskId next_id = 1;
  int slice = 64;
  int depth_limit = 1000;
  Task* current = nullptr;

  // ---- variables ----
  std::optional<std::string> get(const Scope& s, const std::string& name) const;
  void write(TaskId writer, Scope& s, const std::string& name, std::optional<std::string> value);
  void set_var(Task& t, const std::string& name, const std::string& v) { write(t.id, *scope_of(t), name, v); }
  void unset_var(Task& t, const std::string& name) { write(t.id, *scope_of(t), name, std::nullopt); }
  std::optional<std::string> var(Task& t, const std::string& name) { return get(*scope_of(t), name); }
  void set_parent(Task& t, const std::string& name, std::optional<std::string> v);
  // Puts back a slot of layer S saved earlier (nullopt: S had none).
  static void restore_slot(Scope& s, const std::string& name, const std::optional<Slot>& saved) {
    if (saved) s.vars[name] = *saved;
    else s.vars.erase(name);
  }
  static std::optional<Slot> save_slot(const Scope& s, const std::string& name) {
    auto it = s.vars.find(name);
    if (it == s.vars.end()) return std::nullopt;
    return it->second;
  }
  Scope* scope_of(Task& t) { return t.frames.back().scope.get(); }
  ScopeP new_layer(const ScopeP& parent, TaskId owner, bool snapshot);

  // ---- evaluation ----
  // REC: when given, every variable lookup: (0 variable, 1 environment, 2 cache; name; nesting depth of the reference)
  struct Look {
    int kind;
    std::string name;
    int depth;
  };
  std::string expand_text(Task* t, const Scope& s, const std::string& raw, bool quoted, int line,
                          std::vector<Look>* rec = nullptr);
  void expand_arg(Task& t, const Arg& a, int line, std::vector<ExpandedArg>& out, std::vector<Look>* rec = nullptr);
  std::vector<ExpandedArg> expand_args(Task& t, const Cmd& c);
  bool condition(Task& t, std::vector<ExpandedArg> args);

  // ---- running ----
  Task* new_task(const std::string& name);
  void push_code(Task& t, CodeP code, Frame::Kind kind, ScopeP scope, Dir* dir);
  void invoke(Task& t, const std::string& name, std::vector<std::string> args, int line);  // any command, args expanded
  bool step(Task& t);  // runs one command; false when the task stopped (ended or waits)
  void run_task(Task& t);
  void finish(Task& t, bool failed, const std::string& err);
  void fail(Task& t, const std::string& msg);
  void front_fail(Task& t, const std::string& msg);  // a command run in program order failed
  bool run_all(bool block);
  void reap_tasks();
  void return_from(Task& t, const std::vector<std::string>* propagate);
  void pop_frame(Task& t);
  std::string where(const Task& t) const;
  std::string call_stack(const Task& t) const;
  std::string stack_lines(const Task& t) const;
  CodeP load_file(const std::string& path, std::string& err);
  void message(MessageLevel lv, const std::string& text);
  void emit(MessageLevel lv, Task* t, const std::string& cmd, const std::string& text);
  void emit_at(MessageLevel lv, const std::string& at, const std::string& stack, const std::string& text);

  // ---- properties ----
  Dir* dir_of(Task& t) { return t.frames.back().dir; }
  Dir* find_dir(Dir* from, const std::string& path);
  Target* find_target(const std::string& name);
  std::string abs_path(const std::string& base, const std::string& p) const;
  // A source file's full path without "." and "..", which is how sources and their properties are matched.
  std::string source_path(const std::string& base, const std::string& p) const;
  std::optional<std::string> prop_get(int scope, Dir* d, const std::string& obj, const std::string& name, bool inherit);
  bool inherited(int scope, const std::string& name) const;
  std::optional<std::string> dir_prop(Dir* d, const std::string& name);
  std::optional<std::string> target_prop(Target* tg, const std::string& name);
  Target* add_target(Task& t, const std::string& name, const std::string& type);

  // ---- the dependency window (nfcast_cmake_graph.cpp) ----
  enum class Gate { Run, Done, Wait };
  // Before the task runs command PC of its top frame: Run it now, Done (it went into the window: the frame moved past
  // it), or Wait (Blocked until the window moves).
  Gate gate(Task& t, const Cmd& c, int pc);
  Gate gate_pop(Task& t);  // before the top frame ends (its restores and PROPAGATE write variables)
  void advance(Task& t);   // starts and commits the entries that can; ends the task when it is done
  void child_ended(Task& c);
  void abort_task(Task& t);  // discards a task and everything it started, silently
  void discard(Task& t, Entry& e);
  void graph_event(int kind, const Task& t, const Entry* e, const std::string& at, const std::vector<std::uint64_t>& after);

  // ---- processes (nfcast_cmake_proc.cpp) ----
  std::vector<Entry*> procs;
  bool start_process(Entry& e, const std::vector<std::string>& args, std::string& err);
  bool poll_processes(int timeout_ms);  // true when some process ended
  // Commits an entry whose processes ended: its variables, the output that was not captured, COMMAND_ERROR_IS_FATAL.
  void commit_process(Task& t, Entry& e);
  void stop_process(Entry& e);
};

// What execute_process reads and writes, from its arguments (nfcast_cmake_proc.cpp). ARGS: nullopt for an argument
// that is not known yet; SPLICE: an unknown number of unknown arguments at that place.
struct ProcArg {
  std::optional<std::string> v;
  bool splice = false;
};
Effects process_effects(Impl& I, const std::vector<ProcArg>& args, const std::string& base);

// nfcast_cmake_cmds.cpp, nfcast_cmake_proc.cpp
void register_builtins(Impl& I);
void register_process_builtins(Impl& I);
std::string lower(std::string s);
std::string upper(std::string s);
bool is_off(std::string_view v);  // CMake's false constants
int compare_versions(const std::string& a, const std::string& b);
std::optional<double> number(const std::string& s);

}  // namespace cmake
}  // namespace nfcast
