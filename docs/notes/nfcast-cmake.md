# nfcast-cmake: the CMake language with a dependency graph, layered variables and properties

`lib/ast/cmake` is an interpreter for the CMake language in plain C++17, a sibling of nfcast-py (`nfcast-py.md`). It runs
`CMakeLists.txt` files and scripts the way `cmake` configures a project: the same commands, scopes, properties and messages,
with no generator after it. Three things are its own:

- **A dependency graph.** Plain sequential CMake runs concurrently. `execute_process()` starts its processes and the commands
  after it go on while they run, as long as they do not touch what the processes read or write. The paths of a process
  (its COMMAND arguments that look like files, WORKING_DIRECTORY, INPUT/OUTPUT/ERROR_FILE) are its files; processes whose
  paths do not overlap run at once. A command that conflicts waits in order.
- **Layered variables.** A function call, `block()` or `add_subdirectory()` adds a layer over the scope it starts in. It does
  not copy the scope as CMake does. A deferred command keeps the values it read when the graph deferred it.
- **Properties shared live.** Every task reads and writes the same GLOBAL, DIRECTORY, TARGET, SOURCE, TEST, CACHE and INSTALL
  properties and the same cache. `define_property(... INHERITED)` chains them the way CMake does.

```cmake
# plain CMake: the two builds run at the same time, and the message waits for both
execute_process(COMMAND make -C liba OUTPUT_VARIABLE out_a)
execute_process(COMMAND make -C libb OUTPUT_VARIABLE out_b)   # libb's paths do not overlap liba's
message(STATUS "${out_a}")
```

```cpp
nfcast::cmake::State S("/src", "/build");
S.def_command("fetch", [](nfcast::cmake::Call& c) {   // a host command that waits for something
  start_download(c.args()[1], c.task());
  return nfcast::cmake::Reply::suspend();             // its task stops here; the others go on
});
nfcast::cmake::Result r = S.exec(code);
// later, when the download is done:  S.task_set(id, "FETCHED", path); S.resume(id); S.run();
```

## Layout

| File | Contents |
| --- | --- |
| `nfcast_cmake.hpp` | the public API: `State`, `Call`, `Reply`, `Result`, `PropScope`, `MessageLevel` |
| `nfcast_cmake_impl.hpp` | the internals: the parsed code, the layers, the frames and tasks, the property stores |
| `nfcast_cmake_parse.cpp` | the lexer and parser: unquoted, quoted and bracket arguments, bracket comments, legacy unquoted arguments with quotes, the flow-control matching with CMake's error texts |
| `nfcast_cmake_vm.cpp` | the variables and their layers, `${}` expansion, `if()` conditions, messages, the frames, the task scheduler |
| `nfcast_cmake_cmds.cpp` | the built-in commands |
| `nfcast_cmake_graph.cpp` | the dependency graph: the effects of each command, the windows, gates, region summaries, frozen reads, failures |
| `nfcast_cmake_proc.cpp` | `execute_process`: fork/exec pipelines, `poll()` on their pipes, timeouts, path inference |
| `nfcast_cmake_gen.cpp` | the Ninja generator |
| `nfcast_cmake_regex.cpp` | CMake's regular expressions: `.` matches a newline, and matching does not recurse (`std::regex` overflows the stack on a long input) |

## Execution model

The parser turns a file into a flat list of commands. Each flow-control command (`if`/`elseif`/`else`/`endif`, `foreach`,
`while`, `function`, `macro`, `block`) records the index of the command that matches it. A task is a stack of heap frames:
a list file, an `include()`, an `add_subdirectory()`, a function or macro call, a `block()`, a `cmake_language(EVAL)`. Each
frame holds its program counter, its loops and its layer. Nothing uses the C stack, so a task can stop between any two
commands. Recursion stops at a limit of frames ("Maximum recursion depth of N exceeded"), not at the end of the C stack.

### The dependency graph

Each task keeps a window of entries, in program order, for the commands that have not committed yet. An entry is one of:

- **Atomic:** a command with known effects, such as `set`, `string` or `file(READ)`.
- **Process:** an `execute_process`. Its effects are the paths it reads and writes (below).
- **Region:** a control command that conflicts with the window (`if`, `foreach`, `while`, a call to a user function or
  macro), run later by a child task with its effects summarized from the commands it contains.
- **Error:** a front-end failure that happened while the window was not empty. It is ordered after the entries before it.

Every entry has effects: the variables, files, environment variables, output, control flow, properties and functions it reads
and writes. A variable is named (`PFX*` for a prefix, `""` for any), a file is an absolute path (overlapping subtrees
conflict), the output and the control flow are single resources. Two entries conflict when one writes what the other reads or
writes (read-after-write, write-after-read, write-after-write). A write-after-read conflict on a variable that the reader froze
(below) does not hold the writer back.

For each command in the front end the graph decides (`gate`):

- **Run:** nothing in the window conflicts. The command runs now.
- **Defer:** an entry is created in the window. A process is always deferred. A conflicting atomic command is deferred. A
  conflicting control command becomes a region, and a process behind other work keeps running.
- **Wait:** the task is blocked until the window has progressed. Host commands and the builtins the graph does not model
  (a barrier) wait for an empty window.

An entry commits when every entry it depends on has committed (for a process: when it has exited, and its output and
results are set). Commits happen in program order per task. An entry that may fail (a process with
`COMMAND_ERROR_IS_FATAL`, any region, a command with an error) also writes the control flow, so the commands after it wait
for it to succeed.

Deferred commands read their variables from a copy: when an entry is deferred, the non-pending variables it reads are copied
into an overlay layer (`overlay=true`), and its writes go to the parent. An undefined variable is copied too, so a deeper
value does not show through. Reads through `$CACHE{}` are not copied.

Regions are summarized in two passes. The first collects every name the region may write (function parameters, `ARGV*` and
`CMAKE_CURRENT_FUNCTION*` count as writes). The second reads the current values of the names it reads that are neither
pending nor written. A region that lets `break`, `continue` or `return` out of it, includes a file, or calls a host command
or an unknown command cannot be summarized; it waits instead.

When a deferred entry fails, the entries after it in the window are discarded (their processes are killed and their child
tasks aborted), the front end stops, and the entries before it finish. The error is printed in script order.

### Path inference for processes

A process reads and writes the paths in its arguments:

- Words of the COMMAND arguments are split on whitespace and shell metacharacters. `--opt=path` and `-Ipath` are handled.
- A word is a path when it is absolute, contains `/`, exists relative to the working directory, or looks like `name.ext`
  (pure version numbers do not count).
- Paths are read and written, except under the system directories (`/usr`, `/bin`, `/lib*`, `/etc`, `/opt`, `/proc`, `/dev`,
  `/sys`, ...), which are only read. The executable is read when it contains `/`.
- `INPUT_FILE` is read; `OUTPUT_FILE` and `ERROR_FILE` are written. Relative words resolve against `WORKING_DIRECTORY`, or
  the process's directory when it is absent.
- When the arguments are unknown (a COMMAND built from variables that are not yet set), the effects are wildcards and are
  refined when the process starts.

This is an estimate, and it is conservative in one direction: a path that is missed lets two processes run together that
touch the same file. A process that really does need an order should write its output to a path it names, or be run from
one command after the other with `COMMAND_ERROR_IS_FATAL`.

### Output and events

Output of a process whose stream is not captured is buffered and written in script order at its commit, through
`State::on_output` (by default the output goes to the process's own stdout and stderr). `State::on_graph` receives a
`GraphEvent` for each Defer, Start, Commit, Wait and Discard, with the task, the position (`file:line (command)`), what it is,
and the entries it waits for. `NFCAST_CMAKE_GRAPH=1` prints these events in `tests/nfcast-cmake/driver`.

### Tasks from the host

`exec`, `call`, `spawn` and `spawn_call` start tasks; `run`, `wait`, `result`, `finished`, `forget` and `tasks` drive and
inspect them. Tasks started by `spawn` run interleaved, round robin, in slices of commands (`State::set_slice`). The order is
deterministic: it depends only on the scripts and on when processes and the host finish. A task is Ready, Blocked (its window
or a process), WaitHost (a host command returned `Reply::suspend()`), Done or Failed.

When every task waits for a process, `State::run(true)` blocks in `poll()`.

### Variables and their layers

A layer maps names to slots. A slot holds one of four things: a value, an unset (it hides the name in the layers below), a
frozen "gone" (for a deferred command's copy of an undefined name), or a live variable from the host. A read walks the layers
from the top down to the directory scope, then reads the cache. A write goes to the top layer.

- `set(... PARENT_SCOPE)` writes the layer below the calling layer. First, it copies the old value into the calling layer,
  so the callee keeps seeing its own value, as in CMake.
- `block()` and `function()` push a layer. `macro()` pushes none: the macro body is the definition's text with `${ARGN}`,
  `${ARGV0}` and the parameters replaced, as in CMake. `add_subdirectory()` pushes a layer and a new directory.
- `return(PROPAGATE ...)` and `block(PROPAGATE ...)` write the listed names (or unsets) to the layer below.

Variables that tasks must share live go in the cache, a GLOBAL property or a live variable from the host (`State::def_live`).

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
as CMake does. The scheduler reads the pipes with `poll()` and reaps the children with `waitpid(WNOHANG)`. When a timeout ends
a process, the result is "Process terminated due to timeout". Ending a task or the `State` kills its remaining children.
Inside `cmake_language(CALL execute_process ...)` the process is run to its end before the call returns.

## Commands

| Group | Commands |
| --- | --- |
| Variables and messages | `set` (`CACHE`, `PARENT_SCOPE`, `ENV`), `unset`, `option`, `mark_as_advanced`, `message` (all modes, `CHECK_START`/`PASS`/`FAIL`), `math` (`EXPR`, `OUTPUT_FORMAT`) |
| Text and lists | `string` (`APPEND`, `PREPEND`, `CONCAT`, `JOIN`, `LENGTH`, `SUBSTRING`, `FIND`, `REPLACE`, `TOLOWER`, `TOUPPER`, `STRIP`, `REPEAT`, `COMPARE`, `REGEX MATCH/MATCHALL/REPLACE`, `ASCII`, `HEX`, `MAKE_C_IDENTIFIER`, `GENEX_STRIP`, `CONFIGURE`, `JSON` (`GET`, `TYPE`, `LENGTH`, `MEMBER`, `EQUAL`, `ERROR_VARIABLE`, read with `nfcpoly::Json`), `MD5`/`SHA*`, `TIMESTAMP`), `list` (every subcommand, including `SORT`, `FILTER`, `TRANSFORM`), `cmake_parse_arguments` (also `PARSE_ARGV`), `separate_arguments` |
| Flow | `if`, `foreach` (`RANGE`, `IN LISTS/ITEMS/ZIP_LISTS`), `while`, `break`, `continue`, `function`, `macro`, `block`, `return`, `include`, `add_subdirectory`, `cmake_language` (`CALL`, `EVAL CODE`, `GET_MESSAGE_LOG_LEVEL`), `cmake_minimum_required`, `cmake_policy`, `project` |
| Properties | `set_property`, `get_property`, `define_property`, `get_cmake_property`, `set/get_target_property`, `set/get_directory_property`, `set_source_files_properties`, `get_source_file_property`, `set_tests_properties`, `get_test_property` |
| Targets | `add_executable`, `add_library` (types, `ALIAS`, `IMPORTED`, `INTERFACE`), `add_custom_target`, `add_test`, `target_include_directories`, `target_compile_definitions`, `target_compile_options`, `target_compile_features`, `target_link_libraries`, `target_link_options`, `target_sources`, `include_directories`, `add_compile_definitions`, `add_compile_options`, `add_link_options`, `add_definitions`, `link_directories`, `link_libraries`, `target_precompile_headers` (a `.gch` per target and language with GCC, `-include` otherwise), `source_group` (no effect) |
| Files | `file` (`READ`, `STRINGS`, `WRITE`, `APPEND`, `TOUCH`, `MAKE_DIRECTORY`, `CHMOD`, `CHMOD_RECURSE`, `REMOVE`, `REMOVE_RECURSE`, `GLOB`, `GLOB_RECURSE`, `RELATIVE_PATH`, `TO_CMAKE_PATH`, `REAL_PATH`, `CONFIGURE`, `SIZE`, `GENERATE`, `COPY`), `configure_file` (`#cmakedefine`, `#cmakedefine01`, `@ONLY`), `get_filename_component`, `find_program`, `find_path`, `find_file`, `find_library`, `site_name`, `cmake_host_system_information` |
| Processes | `execute_process` (through the graph) |
| Accepted, no effect | `enable_testing`, `enable_language`, `source_group` |

Targets keep the properties CMake gives them. These are the usage requirements and their `INTERFACE_` forms (with
`$<LINK_ONLY:>` for the private links of a static library), the properties initialized from `CMAKE_<PROP>` variables,
`define_property(... INITIALIZE_FROM_VARIABLE)`, and the directory's include directories and compile options and
definitions. Configuring keeps generator expressions as text; the generator evaluates them.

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

## Generating build files

After a successful configure, `State::generate_ninja()` writes `build.ninja` into the top binary directory (creating it), as
CMake's generate step does. `tests/nfcast-cmake/driver.cpp` calls it; a generate failure is reported on stderr and exits 1.

What it writes:

- One compile edge per source file, through the `CXX_COMPILER` or `C_COMPILER` rule with a depfile. The flags are the
  language standard (`CXX_STANDARD`, `CXX_EXTENSIONS`), `CMAKE_<LANG>_FLAGS`, the build type's `CMAKE_<LANG>_FLAGS_<CONFIG>`
  (when unset: Debug `-g`, Release `-O3 -DNDEBUG`, MinSizeRel `-Os -DNDEBUG`, RelWithDebInfo `-O2 -g -DNDEBUG`),
  `COMPILE_DEFINITIONS`, `INCLUDE_DIRECTORIES` and `COMPILE_OPTIONS`. Nothing is probed: a flag is used only if a variable
  or property names it.
- Links for executables, shared and static libraries (`ar qc` and `ranlib` for archives), with the `LINK_*` options,
  `LINK_DIRECTORIES` and the output names and directories (`OUTPUT_NAME`, `*_OUTPUT_DIRECTORY`, `ARCHIVE_OUTPUT_NAME`,
  `LIBRARY_OUTPUT_NAME`, `LINKER_LANGUAGE`). Objects of a source list that are `.o` files are linked directly.
- `add_custom_command(OUTPUT ...)` steps, `add_custom_command(TARGET ... PRE_BUILD|PRE_LINK|POST_BUILD)` as stamp edges, and
  `add_custom_target` (with `ALL` when given), each run in its `WORKING_DIRECTORY` (default: the binary directory). `add_dependencies`
  orders targets. `EXCLUDE_FROM_ALL` targets are left out of `all`.
- Phony targets: `all`, `default` and one `<dir>/all` per directory, each target's name, and the output files.
- Install rules: `install(TARGETS ...)` with the RUNTIME, LIBRARY, ARCHIVE, PUBLIC_HEADER and PRIVATE_HEADER groups,
  `install(FILES)`, `install(PROGRAMS)` and `install(DIRECTORY)` (a directory as a whole). DESTINATION is relative to
  `CMAKE_INSTALL_PREFIX` (default `/usr/local`) or absolute. A group without one uses CMake's default: `bin` for RUNTIME,
  `lib` for LIBRARY and ARCHIVE, `include` for the header groups. PERMISSIONS replaces the default mode: files 0644,
  programs 0755, shared libraries and executables 0755, static archives 0644, and a directory's contents 0755 for
  directories and 0644 for files (or the source's modes with USE_SOURCE_PERMISSIONS). CONFIGURATIONS is checked
  against `CMAKE_BUILD_TYPE` when the file is written. OPTIONAL skips a missing file. DESTDIR is read when the install runs.
  - `install` installs every rule not marked EXCLUDE_FROM_ALL, after `all`. `install/<component>` installs the rules of
    one component, excluded ones included. CMake names the component targets differently, and the generator's steps print
    only the copies, not CMake's directory lines.
  - Each step runs every time (its target output file is never created), as CMake's install does.
  - `install(DIRECTORY ... FILES_MATCHING PATTERN p [EXCLUDE])` copies the matching files of the tree with their
    directories; `find` filters when the install runs. `install(FILES ... RENAME name)` renames one file.
  - `install(DIRECTORY ... REGEX r [EXCLUDE])` matches `r` (POSIX extended) against the path; EXCLUDE leaves files out
    with or without FILES_MATCHING.
  - `install(TARGETS ... OBJECTS DESTINATION d)` installs an object library's objects under `d/objects[-<Config>]/<target>`.
    `FILE_SET <set> DESTINATION d` installs a `target_sources(FILE_SET)` of type HEADERS, keeping each header's place
    below its base directory (other file set types, CXX_MODULES included, are refused).
  - `install(DIRECTORY dir/)` (with the trailing slash) copies the contents of `dir` into the destination.
  - `install(TARGETS ... EXPORT name)` and `install(EXPORT name NAMESPACE ns DESTINATION d [FILE f])` write an export file
    under `CMakeFiles/Export` at generate time and install it. This is a simplified file, not CMake's: the targets are
    IMPORTED at the places their artifacts are installed, with their INTERFACE_* properties (INSTALL_INTERFACE is relative
    to the prefix, BUILD_INTERFACE is left out). The artifacts are named in one `<name>-<config>.cmake` beside it, as in
    CMake.
  - `install(CODE "...")` is written to a script under the binary directory at generate time, and `install(SCRIPT f)`
    names a file; each runs as `cmake -P` when the install runs, with `CMAKE_INSTALL_PREFIX`, `CMAKE_INSTALL_CONFIG_NAME`
    and `CMAKE_INSTALL_COMPONENT` set. It is a separate cmake process, not this engine, and it does not see DESTDIR.
  - RPATH is as CMake sets it. Installed programs and libraries have `INSTALL_RPATH` (with the directories of libraries
    outside the project under `INSTALL_RPATH_USE_LINK_PATH`), honouring `BUILD_WITH_INSTALL_RPATH`, `SKIP_BUILD_RPATH`,
    `CMAKE_SKIP_INSTALL_RPATH` and `CMAKE_SKIP_RPATH`. CMake rewrites the file's RPATH while installing; here a target
    whose two differ is linked a second time (under `CMakeFiles/CMakeRelink.dir`, as part of `all`) and that file is
    installed.
  - Not generated, and each fails the generate step with its name:
    RUNTIME_DEPENDENCY_SET, the RESOURCE group and NAMELINK_ONLY. The FRAMEWORK and BUNDLE
    groups install nothing off Apple, as in CMake, and fail the generate step on Apple hosts.
  - `file(GENERATE OUTPUT o CONTENT c | INPUT i)` writes its file at generate time, with generator expressions expanded
    (without a target: `TARGET`, `CONDITION` and `NEWLINE_STYLE` are accepted and not applied).

Generator expressions that the generator evaluates: `$<CONFIG:...>`, `$<COMPILE_LANGUAGE:...>`, `$<BOOL:...>`, `$<NOT:...>`,
`$<AND:...>`, `$<OR:...>`, `$<BUILD_INTERFACE:...>`, `$<INSTALL_INTERFACE:...>`, `$<LINK_ONLY:...>`, `$<COMMA>`,
`$<SEMICOLON>`, `$<ANGLE-R>`, `$<TARGET_FILE:...>`, `$<TARGET_FILE_DIR:...>`, `$<TARGET_FILE_NAME:...>` and
`$<TARGET_LINKER_FILE:...>`, `$<PLATFORM_ID:...>`, `$<STREQUAL:...>`, `$<EQUAL:...>`, the `$<VERSION_*:...>` comparisons,
`$<IN_LIST:...>`, `$<IF:...>`, `$<C_COMPILER_ID>` and `_VERSION` (and the CXX ones), `$<COMPILE_LANG_AND_ID:...>`,
`$<TARGET_PROPERTY:...>`, `$<TARGET_FILE_BASE_NAME:...>` and `$<TARGET_OBJECTS:...>`. Any other one fails the generate step rather than being written out wrong. A custom command argument
that evaluates to nothing is dropped, as in CMake.

Compile lines also get, as CMake writes them: `-std` only when the compiler's default does not do (by the CMP0128
setting of the directory), `-fPIE` or `-fPIC`, `-fvisibility=` and `-fvisibility-inlines-hidden`, `<name>_EXPORTS` for a
shared library, and `-isystem` for SYSTEM and imported include directories. Object libraries named in
`target_link_libraries` are linked into the target that names them. Assembly sources are compiled, with the C compiler
and `CMAKE_ASM_FLAGS`, in a project that enables `ASM`.

Not yet: `cmake_install.cmake` (the install steps are written into build.ninja and `CMakeFiles/nfcast_install.sh`
instead), and any other generator.

Verified against real CMake 3.28.3: `3rd/edg` configures to the same five files (after path normalization), and `ninja -n all`
plans the same 660 steps (642 compiles, 650 links including 9 archives) as CMake's own generator.
`tests/nfcast-cmake/generate/basic` builds and runs with ninja in `tests/nfcast-cmake/run.sh`. `generate/install` installs
the same files with the same permissions as `cmake --install` on CMake 3.28, for the install target and for
`install/tools`.

Compile features: `target_compile_features(... cxx_std_NN)` (its own and its used targets' INTERFACE ones) raises the
standard, and the compile line gets `-std=gnu++NN` as CMake writes it. `CMAKE_<LANG>_COMPILER_LAUNCHER` (from the cache or
from the environment, as CMake reads it) runs before the compiler on compile lines only.

Verified on abseil (`abseil-cpp` at 7ebc2f0, built in a scratch copy with stubs outside the repository: `file(GENERATE)` written
as `file(WRITE)`, and shims for CTest and a few modules): configure and generate succeed, `ninja` builds all 253 steps, and the
compile lines match `cmake -G Ninja` except that the compiler is spelled `c++` rather than `/usr/bin/c++`. The install tree
matches CMake's file for file and permission for permission (the export files' text is simpler, see above). The archives differ from
CMake's only in debug information, since the object code is the same. Configure and generate together take about 170 ms
here, and CMake 3.28 about 500 ms on the same tree.

Verified for Emscripten on the EDG front end (`scripts/setup-pathb.sh` with `PATHB_EMSCRIPTEN=1`, Ubuntu's emscripten 3.1.6):
with the Emscripten toolchain file, configure and generate give the same 236 build commands as `emcmake cmake -G Ninja`, up to
token order and paths. Configure and generate take about 0.63 s, and `emcmake cmake` about 1.35 s. CMake runs emcc four times
(two version probes in the toolchain file, two linker probes), about 0.5 s of the total. Those probes cannot be skipped by
seeding the cache: a seeded `CMAKE_C_COMPILER_VERSION` makes the generate step fail on the C++ dialect check. Building the
tree fails at `mk_errinfo` under node 18 in this environment, with the real build too (the module cannot parse its own
`.wasm` URL), so the generated commands were compared, not a finished build.

## Compared with CMake on real projects

The source trees of 44 nixpkgs packages that CMake 3.28.3 configures (with no options) were configured with both, and
the compile commands they plan compared source by source, flags as a set (their order, the link commands' flags and the
build itself are not compared). All 44 configure and plan the same compile commands.

## The command line: `nfcxx cmake`

`tools/cmake` builds `build/nfcmake` (`ninja -C tools/cmake`; `nfcxx cmake ...` does it on first use), which takes:

| Form | What it does |
| --- | --- |
| `[-S src] [-B build] [-D var[:type]=v] [-U glob] [-C script] [-G Ninja] [--toolchain f] [--install-prefix d] [--fresh]`, or one path (a source or a build directory) | configures and generates, keeping the cache in `CMakeCache.txt`; `CFLAGS`, `CXXFLAGS`, `ASMFLAGS` and `LDFLAGS` seed the flags the first time |
| `--build dir [-t target...] [-j N] [-v] [--clean-first] [--config c] [-- ninja arguments]` | runs ninja, which configures again first when a file the configure read has changed |
| `--install dir [--prefix d] [--component c]` | installs what is built (`CMakeFiles/nfcast_install.sh`); it builds nothing, as CMake |
| `-E <command>` | `echo`, `echo_append`, `copy`, `copy_if_different`, `copy_directory`, `make_directory`, `rm`, `remove`, `remove_directory`, `rename`, `touch`, `touch_nocreate`, `create_symlink`, `create_hardlink`, `cat`, `compare_files`, `chdir`, `env`, `sleep`, `time`, `true`, `false`, `tar` and the `*sum` commands (the last two by the host's tools) |
| `[-D ...] -P script` | runs a script |

`CMAKE_COMMAND` is this program, so custom commands, `ExternalProject` and `FetchContent` run it too. It runs every
command in script order (`State::sequential`): the dependency graph infers conflicts from the arguments of a process,
and a script like `ExternalProject`'s git clone steps touches more than its arguments name.

`nfcxx ctest` is `build/nfctest`, a link to the same program. A directory with `enable_testing()` gets a
`CTestTestfile.cmake` in CMake's format (CMake's `ctest` reads it too), and the build has a `test` target. It takes
`-N`, `-R`, `-E`, `-L`, `-LE`, `-j`, `-V`, `-Q`, `-C`, `--test-dir`, `--output-on-failure`, `--stop-on-failure`,
`--rerun-failed`, `--repeat`, `--timeout`, `--no-tests`, `--output-junit`, `--preset` and `--build-and-test`, and honours the usual test properties: the working
directory, environment and its modifications, pass, fail and skip expressions, `WILL_FAIL`, `DISABLED`, `TIMEOUT`,
`DEPENDS`, fixtures, `RESOURCE_LOCK`, `RUN_SERIAL`, `PROCESSORS`, `COST`, `LABELS` and `REQUIRED_FILES`.
`gtest_discover_tests` works through `TEST_INCLUDE_FILES`. It does no dashboard steps (`-D`, `-S`, `-T`), keeps no
timing data between runs to order parallel tests by.

`find_package` searches find modules and package configuration files (with their version files) under CMake's prefixes.
It reads the user package registry (nothing writes it: `export(PACKAGE)` does nothing), and takes no notice of
`NO_CMAKE_FIND_ROOT_PATH`-style re-rooting. `install(EXPORT)` and `export()` write a main file and one
`-<config>.cmake` file for the build type, simpler than CMake's.

`-N` (no configure) and `-L`, `-LA`, `-LH`, `-LAH` list the cache. `--preset` and `--list-presets` read
`CMakePresets.json` and `CMakeUserPresets.json` (`include`, `inherits`, `hidden`, `condition`, the macros): configure
presets for `cmake`, build presets for `--build`, test presets for `ctest`. A build or test preset uses the options
listed above that have an equivalent here; the others are ignored.

Not there, and refused where asked for: other generators, `--workflow`, `--open`, the other `-E` commands. A toolchain file is included before the project's `CMakeLists.txt`
rather than by `project()`.

Where what is installed differs from CMake's: the text of an export set's files is simpler.

`tests/nfcast-cmake/cli.sh` checks both; `CMAKE=cmake cli.sh cmake` holds the same expectations against CMake itself.

## Limitations

- Only the Ninja generator; `install(EXPORT)` writes the simplified file described above. `project()` sets the
  project variables, and the compiler and system variables come from the host the engine was built with (`CMAKE_CXX_COMPILER_ID`, `CMAKE_CXX_COMPILER_VERSION`, `CMAKE_SYSTEM_NAME`,
  `CMAKE_SYSTEM_PROCESSOR`). Compiler checks run: `try_compile` and `try_run` compile and link with `CMAKE_C_COMPILER` /
  `CMAKE_CXX_COMPILER` (flags from `CMAKE_<LANG>_FLAGS`, `CMAKE_FLAGS`, `COMPILE_DEFINITIONS`, `LINK_LIBRARIES`, `COPY_FILE`),
  in a temporary directory under the binary directory, without a try_compile project; their results are internal cache
  entries, so the `Check*` modules work. `FetchContent` runs as CMake's own module does (its sub-build included), so
  onnxsim's protobuf download configures; the `build_command()` builtin returns `CMAKE_MAKE_PROGRAM` or `cmake --build .`.
- `include()` and `find_package()` (module mode) search `CMAKE_MODULE_PATH`, then CMake's own modules in `CMAKE_ROOT/Modules`
  (`CMAKE_ROOT` is the newest `/usr/share/cmake-X.Y` or `/usr/local/share/cmake-X.Y`, or `NFCAST_CMAKE_ROOT`). Known gaps
  there: `export(PACKAGE)`, and
  `$<TARGET_PROPERTY>` beyond the plain property lookup. `$<C_COMPILER_ID:...>` and `$<CXX_COMPILER_ID:...>` are evaluated;
  other `$<..._COMPILER_ID>` and version genexes are not.
- `find_package()` searches as "The command line" describes: `Find<Pkg>.cmake` modules, then the package
  configuration files. The `<Pkg>_FIND_*` variables are set as CMake sets them.
- `find_library()` and `find_path()` search HINTS and PATHS, `CMAKE_LIBRARY_PATH` or `CMAKE_INCLUDE_PATH`, then the system
  prefixes (`CMAKE_SYSTEM_PREFIX_PATH`, else `/usr/local`, `/usr`, `/`) with the `lib/<arch>`, `lib64` and `lib` (or `include`)
  directories and PATH_SUFFIXES, and cache the result. Names are `lib<name>.so` then `lib<name>.a`, or the name itself when it
  has a dot. No frameworks and no `CMAKE_FIND_ROOT_PATH`. `CMAKE_LIBRARY_ARCHITECTURE` is
  set once C or CXX is enabled, from the directories under `/usr/lib` (as CMake does on Linux).
- Generator expressions are evaluated only by the Ninja generator, and only the forms listed under "Generating build files".
- A command error ends its task (script mode), where a CMake project would go on to the next command.
- `cmake_policy()` records settings (`GET`, `PUSH` and `POP` answer as CMake does), but only CMP0128 changes anything:
  the behaviour is otherwise that of CMake 3.28 with every policy NEW.
- `break()` and `continue()` in a macro body leave only loops inside that macro.
- Path inference is a heuristic (above): a process whose files are not visible in its arguments can run beside a command that
  uses them.
- A host command is a barrier: nothing after it starts until it returns, and the graph cannot see what it does.
- Regions with a host command, an unknown command, or a `break`/`return` that leaves them wait rather than run concurrently.
- POSIX only: `execute_process` uses `fork`, `poll` and `waitpid`.
- The graph's windows are per task; the event trace lists every deferred entry with the entries it waits for, which grows
  with the window (loops repeat their entries).

## Tests

`tests/nfcast-cmake/run.sh` builds the engine with the host compiler (`$CXX`; `NFCAST_CMAKE_FLAGS=-m32`,
`NFCAST_CMAKE_SANITIZE=1` for ASan and UBSan) and runs two programs:

- `driver.cpp` configures each `tests/nfcast-cmake/cases/*/CMakeLists.txt`. Its stderr must equal the `expected.txt` next to
  it, which real CMake (3.28.3) printed (`tests/nfcast-cmake/regen.sh` rewrites them). There are these cases, among others:
  - `basics`
  - `flow`: loops, functions, macros, `block`, `return`
  - `props`: every property scope, `INHERITED` across three directories, target usage requirements
  - `strings`
  - `files`: `file()`, `configure_file`, `include()` with `RESULT_VARIABLE`
  - `scopes`: `PARENT_SCOPE` through functions, blocks and directories
  - `messages`: every mode, wrapping, call stacks
  - `graph`: loops of processes beside `if` checks, deferred function and macro calls, `configure_file` after a process
    writes, a loop that reads a frozen value, a `while` over a pending value, uncaptured child stderr, `return(PROPAGATE)`,
    deferred warnings with call stacks
  - `graph-fail`: a FATAL_ERROR in a deferred `if` after a failing process; the commands after it never show
- `generate/*/` projects: the driver writes `build.ninja`, ninja builds it, and the program and the generated file must print
  what `expected.txt` says (skipped when ninja is not installed). With `install-expected.txt` (the files and modes CMake
  installed), `ninja install` and `install/tools` must install the same files.
- `host.cpp` checks:
  - the processes of a sequence running at once (three 0.4 s sleeps end in under a second)
  - the order of deferred and committed commands, and what a failure discards
  - the snapshots a spawned task sees
  - pipelines, merged and split streams, a program that is missing, `TIMEOUT`, `COMMAND_ERROR_IS_FATAL`
  - host commands as barriers, and host commands that suspend
  - live variables, `call()` and its propagated variables
  - `cmake_language(CALL execute_process ...)`
  - a GLOBAL property used as a mailbox between tasks
  - 900 nested calls, and the depth limit
  - the compiler and system variables (`CMAKE_CXX_COMPILER_ID`, ...) and `file(CHMOD)`/`CHMOD_RECURSE`

All of these pass with g++, with ASan and UBSan, with `-m32`, and when nfcxx builds them (`CXX=$PWD/nfcxx`, both
`NFCXX_BACKEND=gcc` and `pathb`). CI runs the host build and `-m32` in the "nfcast engine and tier (Path B backend)" leg.
The nfcpoly legs (`tests/poly/cmake.cpp`) build the engine with nfcxx through `tests/poly/run.sh`.
