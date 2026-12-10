// nfcast-cmake: an embeddable interpreter for the CMake language (docs/notes/nfcast-cmake.md).
//
// Scripts run as tasks on heap frames: a CMake function call, include(), add_subdirectory(), a loop or a block() never
// uses the C stack, so any task can stop between two commands and continue later. Several tasks run interleaved on one
// thread (cooperative, deterministic round robin): a script starts one with async(), waits for it with await(), and a
// task that runs execute_process() waits for its processes while the others go on. A host command can stop its task too
// (Reply::suspend) and the host continues it with resume().
//
// Variables are layered: every function, block(), add_subdirectory() and async task adds a layer over the scope it starts
// in instead of copying it. Reads walk the layers down to the directory scope, then the cache. Writes go to the top layer
// only; set(... PARENT_SCOPE) and return(PROPAGATE) write the layer below. A task spawned by async() sees the variables
// as they were when it started (a write to a layer it looks through keeps the old value for it), and what it sends to its
// caller (PARENT_SCOPE from its top layer, return(PROPAGATE)) arrives in the awaiting scope at await().
// The cache and the properties (GLOBAL, DIRECTORY, TARGET, SOURCE, TEST, CACHE, INSTALL) are shared by all tasks, live.
// Properties declared INHERITED chain TARGET/SOURCE/TEST -> DIRECTORY -> parent directories -> GLOBAL.
//
// Not thread safe: one State is used by one thread at a time.
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nfcast {
namespace cmake {

using TaskId = std::uint64_t;
class State;
struct Impl;
struct Task;

// What a host command returns.
struct Reply {
  enum Kind { Ok, Error, Suspend } kind = Ok;
  std::string message;
  static Reply ok() { return Reply(); }
  static Reply error(std::string msg) {
    Reply r;
    r.kind = Error;
    r.message = std::move(msg);
    return r;
  }
  // Stops the calling task until State::resume (or State::fail) names it. Variables the host sets meanwhile with
  // State::task_set land in the scope the command was called from.
  static Reply suspend() {
    Reply r;
    r.kind = Suspend;
    return r;
  }
};

// One invocation of a host command.
class Call {
 public:
  Call(State* st, Task* t, std::string name, std::vector<std::string> args)
      : st_(st), t_(t), name_(std::move(name)), args_(std::move(args)) {}
  const std::string& name() const { return name_; }               // as written (case kept)
  const std::vector<std::string>& args() const { return args_; }  // expanded: variable references, lists split
  TaskId task() const;
  State& state() const { return *st_; }
  // The variables of the calling scope.
  std::optional<std::string> get(std::string_view var) const;
  void set(const std::string& var, const std::string& value) const;
  void unset(const std::string& var) const;
  void set_parent(const std::string& var, const std::string& value) const;  // set(var value PARENT_SCOPE)
  std::string file() const;
  int line() const;

 private:
  State* st_;
  Task* t_;
  std::string name_;
  std::vector<std::string> args_;
};
using Command = std::function<Reply(Call&)>;

// The end of a task (or how far it got).
struct Result {
  enum Status { Done, Failed, Waiting } status = Done;
  TaskId task = 0;    // the task that ran (exec, call: forgotten once Done or Failed)
  std::string error;  // Failed: "file:line (command): message"
  // The variables the task's bottom frame sent to its caller (set(... PARENT_SCOPE), return(PROPAGATE ...)), in order;
  // nullopt for an unset.
  std::vector<std::pair<std::string, std::optional<std::string>>> propagated;
  bool ok() const { return status == Done; }
};

enum class PropScope { Global, Directory, Target, Source, Test, Cache, Install, Variable };

enum class MessageLevel { Notice, Status, Verbose, Debug, Trace, Warning, AuthorWarning, Deprecation, SendError, FatalError, CheckStart, CheckPass, CheckFail };

class State {
 public:
  // SOURCE_DIR and BINARY_DIR become CMAKE_SOURCE_DIR / CMAKE_BINARY_DIR and the top directory's (default: the current
  // working directory).
  explicit State(std::string source_dir = std::string(), std::string binary_dir = std::string());
  ~State();
  State(const State&) = delete;
  State& operator=(const State&) = delete;

  // ---- configuration ----
  // Where message() goes; TEXT is formatted as CMake prints it ("-- x" for STATUS, "CMake Warning at f:3 (message):\n  x\n").
  // Default: STATUS-like levels to stdout, the rest to stderr; VERBOSE, DEBUG and TRACE dropped.
  std::function<void(MessageLevel, const std::string& text)> on_message;
  // Reads a file for include(), add_subdirectory() and file(READ); default: the file system.
  std::function<bool(const std::string& path, std::string& out)> read_file;

  // A command for every script of this State, case-insensitive like CMake's own. Replaces a built-in of the same name.
  void def_command(const std::string& name, Command c);
  bool has_command(const std::string& name) const;

  // ---- the top directory scope ----
  std::optional<std::string> get(const std::string& var) const;
  void set(const std::string& var, const std::string& value);
  void unset(const std::string& var);
  // A variable whose value is computed on each read; SET may be null (read-only: set() then fails).
  void def_live(const std::string& var, std::function<std::string()> get, std::function<void(const std::string&)> set);
  std::optional<std::string> get_cache(const std::string& var) const;
  void set_cache(const std::string& var, const std::string& value, const std::string& type = "STRING",
                 const std::string& doc = std::string());
  std::string expand(std::string_view text);  // "${A}-${B}" in the top scope, as a quoted argument

  // ---- properties ----
  // OBJECT: the target, source file, test, cache entry or install file; the directory (empty: the top one); unused for
  // GLOBAL and VARIABLE. INHERITED properties chain to the enclosing scopes.
  std::optional<std::string> get_property(PropScope scope, const std::string& object, const std::string& name) const;
  void set_property(PropScope scope, const std::string& object, const std::string& name, const std::string& value);
  std::vector<std::string> targets() const;  // in the order they were added

  // ---- running ----
  // Runs CODE in the top directory scope (variables it sets stay for the next exec) as a new task and drives every task
  // until that one ends or nothing can run (Waiting: it, or a task it awaits, waits for the host).
  Result exec(std::string_view code, const std::string& file = "<string>");
  // Calls the command (a built-in, function, macro or host command) with ARGS taken as they are (no expansion or list
  // splitting), as a new task over the top scope; drives the tasks like exec.
  Result call(const std::string& command, const std::vector<std::string>& args);
  // A task that runs CODE (or calls COMMAND) in its own layer over the top scope; it starts at the next run().
  TaskId spawn(std::string_view code, const std::string& file = "<string>");
  TaskId spawn_call(const std::string& command, const std::vector<std::string>& args);
  // Runs the tasks until none can go on. BLOCK: wait for running processes rather than return while some run.
  // True while unfinished tasks remain.
  bool run(bool block = true);
  // Runs until task T ends or nothing can run.
  Result wait(TaskId t);
  // T's state now: Waiting while it has not ended. Ended tasks are kept until forget().
  Result result(TaskId t) const;
  bool finished(TaskId t) const;
  void forget(TaskId t);
  std::vector<TaskId> tasks() const;  // the unfinished ones
  // Continues a task a host command suspended; fail() makes that command fail with MESSAGE instead.
  void resume(TaskId t);
  void fail(TaskId t, const std::string& message);
  // Sets a variable in the scope of a task's running command (for a suspended host command to give its results).
  void task_set(TaskId t, const std::string& var, const std::string& value);
  // The time slice: how many commands a task runs before the next ready task gets its turn (default 64).
  void set_slice(int commands);

  // CMake's list helpers: "a;b\;c;[x;y]" <-> {"a", "b;c", "[x;y]"}.
  static std::vector<std::string> split_list(std::string_view list, bool keep_empty = false);
  static std::string join_list(const std::vector<std::string>& items);  // escapes ';' in items as "\;"
  static bool is_true(std::string_view value);  // CMake's if(<constant>) rules; a non-constant is false

  Impl* impl() const { return impl_; }

 private:
  Impl* impl_;
};

}  // namespace cmake
}  // namespace nfcast
