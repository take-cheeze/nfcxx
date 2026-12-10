# nfcast-cmake: the CMake language with concurrent tasks, layered variables and properties

`lib/ast/cmake` is an interpreter for the CMake language in plain C++17, a sibling of nfcast-py (`nfcast-py.md`). It runs
`CMakeLists.txt` files and scripts the way `cmake` configures a project: the same commands, scopes, properties and messages,
with no generator after it. Three things are its own:

- **Concurrent tasks.** Several CMake tasks run interleaved on one thread. A script starts one with `async()`, waits for it
  with `await()`, and gives up its turn with `yield()`. `execute_process()` does not block: its task waits for the processes
  while the other tasks go on. A host command can also stop its task and continue it later.
- **Layered variables.** A function call, `block()`, `add_subdirectory()` or async task adds a layer over the scope it
  starts in. It does not copy the scope as CMake does. An async task keeps seeing the variables as they were when it started.
- **Properties shared live.** Every task reads and writes the same GLOBAL, DIRECTORY, TARGET, SOURCE, TEST, CACHE and INSTALL
  properties and the same cache. `define_property(... INHERITED)` chains them the way CMake does.

```cpp
nfcast::cmake::State S("/src", "/build");
S.def_command("fetch", [](nfcast::cmake::Call& c) {   // a host command that waits for something
  start_download(c.args()[1], c.task());
  return nfcast::cmake::Reply::suspend();             // its task stops here; the others go on
});
nfcast::cmake::Result r = S.exec(R"(
  async(a execute_process COMMAND make -C liba OUTPUT_VARIABLE out_a)
  async(b execute_process COMMAND make -C libb OUTPUT_VARIABLE out_b)
  await(${a} ${b})            # both builds ran at the same time
  message(STATUS "${out_a}")
)");
// later, when the download is done:  S.task_set(id, "FETCHED", path); S.resume(id); S.run();
```

## Layout

| File | Contents |
| --- | --- |
| `nfcast_cmake.hpp` | the public API: `State`, `Call`, `Reply`, `Result`, `PropScope`, `MessageLevel` |
| `nfcast_cmake_impl.hpp` | the internals: the parsed code, the layers, the frames and tasks, the property stores |
| `nfcast_cmake_parse.cpp` | the lexer and parser: unquoted, quoted and bracket arguments, bracket comments, legacy unquoted arguments with quotes, the flow-control matching with CMake's error texts |
| `nfcast_cmake_vm.cpp` | the variables and their layers, `${}` expansion, `if()` conditions, messages, the frames, the scheduler |
| `nfcast_cmake_cmds.cpp` | the built-in commands |
| `nfcast_cmake_proc.cpp` | `execute_process`: fork/exec pipelines, `poll()` on their pipes, timeouts |

## Execution model

The parser turns a file into a flat list of commands. Each flow-control command (`if`/`elseif`/`else`/`endif`, `foreach`,
`while`, `function`, `macro`, `block`) records the index of the command that matches it. A task is a stack of heap frames:
a list file, an `include()`, an `add_subdirectory()`, a function or macro call, a `block()`, a `cmake_language(EVAL)`. Each
frame holds its program counter, its loops and its layer. Nothing uses the C stack, so a task can stop between any two
commands. Recursion stops at a limit of frames ("Maximum recursion depth of N exceeded"), not at the end of the C stack.

The scheduler runs the ready tasks round robin. A task runs a time slice of commands (64 by default, `State::set_slice`),
then the next ready task gets its turn. The order is deterministic: it depends only on the scripts and on when processes and
the host finish. A task is in one of these states:

- **Ready:** waiting for its turn.
- **WaitTasks:** in `await()`.
- **WaitProc:** in `execute_process()`.
- **WaitHost:** a host command returned `Reply::suspend()`.
- **Done** or **Failed:** ended.

When every task waits for a process, `State::run(true)` blocks in `poll()`.

### Tasks from scripts

- `async(<handle-var> <command> [<args>...])` starts a task that calls the command with the arguments. The arguments are
  expanded in the calling scope, then passed as they are. The task gets a new layer over the calling scope. The handle is a
  string, `task-<id>`.
- `await(<handle>... [ERROR_VARIABLE <var>])` waits for every named task. A task's `set(... PARENT_SCOPE)` from its own
  layer, and its `return(PROPAGATE ...)`, are kept until the await. They then arrive in the awaiting scope, in the order
  they were made. If an awaited task failed, `await` fails with that task's error. With `ERROR_VARIABLE`, `await` instead
  sets the variable to the error and goes on (an empty string when every task succeeded).
- `yield()` ends the time slice.

### Variables and their layers

A layer maps names to slots. A slot holds one of three things: a value, an unset (it hides the name in the layers below),
or a live variable from the host. A read walks the layers from the top down to the directory scope, then reads the cache.
A write goes to the top layer.

- `set(... PARENT_SCOPE)` writes the layer below the calling layer. First, it copies the old value into the calling layer,
  so the callee keeps seeing its own value, as in CMake.
- `block()` and `function()` push a layer. `macro()` pushes none: the macro body is the definition's text with `${ARGN}`,
  `${ARGV0}` and the parameters replaced, as in CMake. `add_subdirectory()` pushes a layer and a new directory.
- `return(PROPAGATE ...)` and `block(PROPAGATE ...)` write the listed names (or unsets) to the layer below.

An async task's bottom layer is registered as a snapshot on every layer it looks through. Another task can write one of
those layers. Before such a write, the old value is copied into the snapshot, so the async task reads the variables as
they were when it started. This costs one map lookup per layer written that has snapshots, and nothing when no task looks
through it. Variables that tasks must share live go in the cache, a GLOBAL property or a live variable from the host
(`State::def_live`).

### Errors

A command error ends its task, as in `cmake -P` script mode. Project mode goes on to the next command and fails at the end.
The error reads `file:line (command): message`, and `message(FATAL_ERROR)` prints CMake's `CMake Error at ...` block.
`message(SEND_ERROR)` prints the block, lets the task go on, and then ends the task as Failed. Warnings and errors print in
CMake's layout:

- Paragraphs are filled to 77 columns with two spaces after a sentence.
- Lines that start with a space are kept as they are.
- For a message from an `include()`d file, a function or a macro, CMake's `Call Stack (most recent call first):` lines
  are printed.

`tests/nfcast-cmake/cases/messages` checks these against CMake's output.

### execute_process

The options are those of CMake 3.28:

- `COMMAND` (several make a pipeline), `WORKING_DIRECTORY`, `TIMEOUT`
- `RESULT_VARIABLE`, `RESULTS_VARIABLE`, `OUTPUT_VARIABLE`, `ERROR_VARIABLE` (the same variable for both merges the
  streams)
- `INPUT_FILE`, `OUTPUT_FILE`, `ERROR_FILE`
- `OUTPUT_QUIET`, `ERROR_QUIET`, `OUTPUT_STRIP_TRAILING_WHITESPACE`, `ERROR_STRIP_TRAILING_WHITESPACE`
- `COMMAND_ERROR_IS_FATAL ANY|LAST`

The children are forked with `execvp`. A program that cannot be started gives its `strerror` text in the result variable,
as CMake does. The task waits in WaitProc while the scheduler reads the pipes with `poll()` and reaps the children with
`waitpid(WNOHANG)`. When a timeout ends a process, the result is "Process terminated due to timeout". Ending a task or the
`State` kills its remaining children.

## Commands

| Group | Commands |
| --- | --- |
| Variables and messages | `set` (`CACHE`, `PARENT_SCOPE`, `ENV`), `unset`, `option`, `mark_as_advanced`, `message` (all modes, `CHECK_START`/`PASS`/`FAIL`), `math` (`EXPR`, `OUTPUT_FORMAT`) |
| Text and lists | `string` (`APPEND`, `PREPEND`, `CONCAT`, `JOIN`, `LENGTH`, `SUBSTRING`, `FIND`, `REPLACE`, `TOLOWER`, `TOUPPER`, `STRIP`, `REPEAT`, `COMPARE`, `REGEX MATCH/MATCHALL/REPLACE`, `ASCII`, `HEX`, `MAKE_C_IDENTIFIER`, `GENEX_STRIP`, `CONFIGURE`), `list` (every subcommand, including `SORT`, `FILTER`, `TRANSFORM`), `cmake_parse_arguments` (also `PARSE_ARGV`), `separate_arguments` |
| Flow | `if`, `foreach` (`RANGE`, `IN LISTS/ITEMS/ZIP_LISTS`), `while`, `break`, `continue`, `function`, `macro`, `block`, `return`, `include`, `add_subdirectory`, `cmake_language` (`CALL`, `EVAL CODE`, `GET_MESSAGE_LOG_LEVEL`), `cmake_minimum_required`, `cmake_policy`, `project` |
| Properties | `set_property`, `get_property`, `define_property`, `get_cmake_property`, `set/get_target_property`, `set/get_directory_property`, `set_source_files_properties`, `get_source_file_property`, `set_tests_properties`, `get_test_property` |
| Targets | `add_executable`, `add_library` (types, `ALIAS`, `IMPORTED`, `INTERFACE`), `add_custom_target`, `add_test`, `target_include_directories`, `target_compile_definitions`, `target_compile_options`, `target_compile_features`, `target_link_libraries`, `target_link_options`, `target_sources`, `include_directories`, `add_compile_definitions`, `add_compile_options`, `add_link_options`, `add_definitions`, `link_directories`, `link_libraries` |
| Files | `file` (`READ`, `STRINGS`, `WRITE`, `APPEND`, `TOUCH`, `MAKE_DIRECTORY`, `REMOVE`, `REMOVE_RECURSE`, `GLOB`, `GLOB_RECURSE`, `RELATIVE_PATH`, `TO_CMAKE_PATH`, `REAL_PATH`, `CONFIGURE`, `SIZE`), `configure_file` (`#cmakedefine`, `#cmakedefine01`, `@ONLY`), `get_filename_component`, `find_program`, `site_name` |
| Tasks | `async`, `await`, `yield`, `execute_process` |
| Accepted, no effect | `add_custom_command`, `add_dependencies`, `enable_testing`, `enable_language`, `install` |

Targets keep the properties CMake gives them. These are the usage requirements and their `INTERFACE_` forms (with
`$<LINK_ONLY:>` for the private links of a static library), the properties initialized from `CMAKE_<PROP>` variables,
`define_property(... INITIALIZE_FROM_VARIABLE)`, and the directory's include directories and compile options and
definitions. Generator expressions are kept as text and never evaluated.

## Host API

`State` (`nfcast_cmake.hpp`) has these parts:

- **Commands.** `def_command` adds a command; its `Call` reads and writes the caller's variables. A command returns
  `Reply::ok()`, `Reply::error(msg)` or `Reply::suspend()`. A suspended task is continued with `resume(task)`, or
  `fail(task, msg)` makes the command fail. `task_set` gives the command its results meanwhile.
- **Variables.** `get`, `set`, `unset`, `def_live`, `get_cache`, `set_cache` and `expand` work on the top directory scope.
- **Properties.** `get_property`, `set_property` and `targets()`.
- **Running.** `exec(code)` runs code in the top directory scope; what it sets stays for the next `exec`. `call(cmd, args)`
  runs a command in a new layer, and the `Result` lists what it propagated. `spawn` and `spawn_call` start a task, and
  `run`, `wait`, `result`, `finished`, `forget` and `tasks` drive and inspect tasks.
- **Hooks.** `on_message` receives each message as CMake would print it. `read_file` replaces the file system for
  `include()`, `add_subdirectory()` and `file(READ)`.

The preset variables are:

- `CMAKE_SOURCE_DIR`, `CMAKE_BINARY_DIR` and the `CMAKE_CURRENT_*` variables
- `CMAKE_VERSION` 3.28.0
- `UNIX` / `APPLE` / `WIN32`, the `CMAKE_HOST_*` forms and `CMAKE_HOST_SYSTEM_NAME`, from the host the engine was built for
- `NFCAST_CMAKE` (1), so a script can tell it is not running in `cmake`

nfcpoly runs it as the language `"cmake"` (`poly.md`, "CMake").

## Limitations

- No generator and no compiler checks: `project()` sets the project variables but tests no compiler, and `find_package`
  finds nothing (it sets `<Pkg>_FOUND` to 0; with `REQUIRED` it fails). `try_compile`, `FetchContent` and CMake's own
  modules are not provided; `include()` finds only files on `CMAKE_MODULE_PATH` and relative paths.
- Generator expressions are not evaluated.
- A command error ends its task (script mode), where a CMake project would go on to the next command.
- Policies are accepted and ignored: the behaviour is that of CMake 3.28 with every policy NEW.
- `break()` and `continue()` in a macro body leave only loops inside that macro.
- POSIX only: `execute_process` uses `fork`, `poll` and `waitpid`.
- The tasks are cooperative: a task in a long loop with no commands yields only at the end of its slice.

## Tests

`tests/nfcast-cmake/run.sh` builds the engine with the host compiler (`$CXX`; `NFCAST_CMAKE_FLAGS=-m32`,
`NFCAST_CMAKE_SANITIZE=1` for ASan and UBSan) and runs two programs:

- `driver.cpp` configures each `tests/nfcast-cmake/cases/*/CMakeLists.txt`. Its stderr must equal the `expected.txt` next to
  it, which real CMake (3.28.3) printed (`tests/nfcast-cmake/regen.sh` rewrites them). There are seven cases:
  - `basics`
  - `flow`: loops, functions, macros, `block`, `return`
  - `props`: every property scope, `INHERITED` across three directories, target usage requirements
  - `strings`
  - `files`: `file()`, `configure_file`, `include()` with `RESULT_VARIABLE`
  - `scopes`: `PARENT_SCOPE` through functions, blocks and directories
  - `messages`: every mode, wrapping, call stacks
- `host.cpp` (73 checks) checks:
  - the order `async` and `await` run in
  - the snapshot an async task sees
  - three `execute_process` calls running at once (three 0.4 s sleeps end in under a second)
  - pipelines, merged and split streams, a program that is missing, `TIMEOUT`, `COMMAND_ERROR_IS_FATAL`
  - failures through `await(... ERROR_VARIABLE)`
  - host commands that suspend
  - live variables, `call()` and its propagated variables
  - a GLOBAL property used as a mailbox between tasks
  - 900 nested calls, and the depth limit

All of these pass with g++, with ASan and UBSan, with `-m32`, and when nfcxx builds them (`CXX=$PWD/nfcxx`, both
`NFCXX_BACKEND=gcc` and `pathb`). CI runs the host build and `-m32` in the "nfcast engine and tier (Path B backend)" leg.
The nfcpoly legs build the engine with nfcxx through `tests/poly/run.sh`.
