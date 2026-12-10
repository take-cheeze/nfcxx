// nfcast-cmake internals: the parsed code, the variable layers, the frames and tasks, the property stores.
#pragma once
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "nfcast_cmake.hpp"

namespace nfcast {
namespace cmake {

// ---- code ------------------------------------------------------------------------------------------------------
struct Arg {
  enum Kind : unsigned char { Unquoted, Quoted, Bracket } kind;
  std::string text;  // raw: escapes and variable references not yet evaluated (Bracket: the final text)
};

struct Cmd {
  std::string name;  // lower case
  std::string orig;  // as written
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

// ---- variables ---------------------------------------------------------------------------------------------------
struct LiveVar {
  std::function<std::string()> get;
  std::function<void(const std::string&)> set;
};

struct Slot {
  enum Kind : unsigned char { Value, Unset, Live } kind = Value;
  std::string v;
  std::shared_ptr<LiveVar> live;
};

struct Scope;
using ScopeP = std::shared_ptr<Scope>;

struct Scope {
  std::unordered_map<std::string, Slot> vars;
  ScopeP parent;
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

struct Dir {
  std::string source, binary;  // absolute
  Dir* parent = nullptr;
  Props props;
  std::vector<Dir*> subdirs;
  std::vector<Target*> targets;
  std::map<std::string, Props> sources;  // absolute path -> properties
  std::map<std::string, Props> tests;
  ScopeP scope;  // the directory's variable layer
};

struct Target {
  std::string name;
  std::string type;  // EXECUTABLE, STATIC_LIBRARY, ..., UTILITY
  Dir* dir = nullptr;
  Props props;
  bool imported = false;
  std::string alias_of;
};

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
  enum Kind : unsigned char { File, Include, Directory, Function, Macro, Block, Eval } kind = File;
  CodeP code;
  int pc = 0, end = 0;
  ScopeP scope;
  Dir* dir = nullptr;
  std::vector<Loop> loops;
  std::string fn_name;
  // Function / Block / Directory frames: PARENT_SCOPE goes to the task's outbox rather than the layer below (the bottom
  // frame of an async task, whose caller is another task).
  bool to_outbox = false;
  std::vector<std::string> block_propagate;  // block(PROPAGATE ...)
  bool block_vars = true;                     // block(SCOPE_FOR VARIABLES): false when only POLICIES
  // Include / Directory / File: the list-file variables to restore when the frame ends
  std::vector<std::pair<std::string, std::optional<Slot>>> restore;
  int call_line = 0;  // the line of the command that pushed this frame, in the frame below
  std::string call_at;  // where() of that command, for a message's call stack (empty: no entry)
};

struct Proc;  // a running execute_process (nfcast_cmake_proc.cpp)

struct Task {
  TaskId id = 0;
  std::string name;
  std::vector<Frame> frames;
  enum St : unsigned char { Ready, WaitTasks, WaitProc, WaitHost, Done, Failed } st = Ready;
  std::vector<TaskId> awaiting;
  std::string await_error_var;  // await(... ERROR_VARIABLE v)
  std::vector<std::pair<std::string, std::optional<std::string>>> outbox;  // to the caller: PARENT_SCOPE, PROPAGATE
  std::string error;
  bool send_error = false;  // message(SEND_ERROR) ran: the task ends Failed
  std::unique_ptr<Proc> proc;
  std::string host_error;  // State::fail on a host-suspended task
  ScopeP bottom;           // the task's own bottom layer (async, spawn); null when it runs in the top scope
  std::vector<TaskId> waiters;
  bool yielded = false;       // yield(): give the turn away after this command
  bool script_owned = false;  // started by async(): forgotten once an await has taken its result
  CodeP cur_code;             // the command being run, for messages
  int cur_idx = -1;
  Task();
  ~Task();
};

// ---- the interpreter -----------------------------------------------------------------------------------------------
struct Impl;
using Builtin = void (*)(Impl& I, Task& t, const Cmd& c, std::vector<std::string>& args);

struct ExpandedArg {
  std::string v;
  bool quoted;  // a quoted or bracket argument (if(): not dereferenced, not a keyword)
};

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
  std::map<TaskId, std::unique_ptr<Task>> tasks;
  std::deque<TaskId> ready;
  std::vector<TaskId> reap;  // awaited async tasks to delete once no command of theirs is running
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
  std::string expand_text(Task* t, const Scope& s, const std::string& raw, bool quoted, int line);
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
  void wake_waiters(Task& t);
  void try_deliver(Task& w);  // an awaiting task whose tasks have all ended: their results, and the task runs again
  bool run_all(bool block);
  void reap_tasks();
  void return_from(Task& t, const std::vector<std::string>* propagate);
  void pop_frame(Task& t);
  std::string where(const Task& t) const;
  std::string call_stack(const Task& t) const;
  CodeP load_file(const std::string& path, std::string& err);
  void message(MessageLevel lv, const std::string& text);
  void emit(MessageLevel lv, Task* t, const std::string& cmd, const std::string& text);

  // ---- properties ----
  Dir* dir_of(Task& t) { return t.frames.back().dir; }
  Dir* find_dir(Dir* from, const std::string& path);
  Target* find_target(const std::string& name);
  std::string abs_path(const std::string& base, const std::string& p) const;
  std::optional<std::string> prop_get(int scope, Dir* d, const std::string& obj, const std::string& name, bool inherit);
  bool inherited(int scope, const std::string& name) const;
  std::optional<std::string> dir_prop(Dir* d, const std::string& name);
  std::optional<std::string> target_prop(Target* tg, const std::string& name);
  Target* add_target(Task& t, const std::string& name, const std::string& type);

  // ---- processes (nfcast_cmake_proc.cpp) ----
  std::vector<Task*> procs;
  bool start_process(Task& t, std::vector<std::string>& args, std::string& err);
  bool poll_processes(int timeout_ms);  // true when some process ended
  void finish_process(Task& t);
  void stop_process(Task& t);
};

// nfcast_cmake_cmds.cpp, nfcast_cmake_proc.cpp
void register_builtins(Impl& I);
void register_process_builtins(Impl& I);
std::string lower(std::string s);
std::string upper(std::string s);
bool is_off(std::string_view v);  // CMake's false constants
std::optional<double> number(const std::string& s);

}  // namespace cmake
}  // namespace nfcast
