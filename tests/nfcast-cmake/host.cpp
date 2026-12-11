// nfcast-cmake's dependency graph and host API: plain CMake whose execute_process calls run at the same time, in the order
// and with the errors CMake would give; host commands that suspend, live variables, properties and the cache shared
// between tasks.
#include <sys/stat.h>
#include <stdlib.h>

#include <chrono>
#include <cstdio>
#include <string>
#include <vector>

#include "nfcast_cmake.hpp"

using nfcast::cmake::Call;
using nfcast::cmake::MessageLevel;
using nfcast::cmake::Reply;
using nfcast::cmake::Result;
using nfcast::cmake::State;

static int fails = 0, checks = 0;
#define CHECK(cond)                                                          \
  do {                                                                       \
    ++checks;                                                                \
    if (!(cond)) {                                                           \
      ++fails;                                                               \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);            \
    }                                                                        \
  } while (0)
#define CHECK_EQ(a, b)                                                                                    \
  do {                                                                                                    \
    ++checks;                                                                                             \
    std::string x_ = (a), y_ = (b);                                                                       \
    if (x_ != y_) {                                                                                       \
      ++fails;                                                                                            \
      std::printf("FAIL %s:%d: %s\n  got:  [%s]\n  want: [%s]\n", __FILE__, __LINE__, #a, x_.c_str(), y_.c_str()); \
    }                                                                                                     \
  } while (0)

struct Captured {
  std::string out;
  void attach(State& S) {
    S.on_message = [this](MessageLevel, const std::string& text) { out += text; };
  }
};

static double seconds_since(std::chrono::steady_clock::time_point t0) {
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

static std::string temp_dir() {
  char tmpl[] = "/tmp/nfcast-cmake-host-XXXXXX";
  const char* d = mkdtemp(tmpl);
  return d ? d : "/tmp";
}

// The events of the dependency graph, as "Kind what at" lines.
struct Trace {
  std::vector<std::string> lines;
  void attach(State& S) {
    S.on_graph = [this](const nfcast::cmake::GraphEvent& g) {
      static const char* k[] = {"Defer", "Start", "Commit", "Wait", "Discard"};
      lines.push_back(std::string(k[g.kind]) + " " + g.what + " " + g.at);
    };
  }
  int count(const std::string& prefix) const {
    int n = 0;
    for (auto& l : lines) n += l.compare(0, prefix.size(), prefix) == 0;
    return n;
  }
  int index(const std::string& line) const {
    for (std::size_t i = 0; i < lines.size(); ++i)
      if (lines[i] == line) return static_cast<int>(i);
    return -1;
  }
};

// Plain CMake: the processes of independent execute_process calls run at the same time; the checks after them wait in the
// window; what is printed is what CMake running the commands in order prints.
static void parallel() {
  State S;
  Captured c;
  c.attach(S);
  Trace tr;
  tr.attach(S);
  auto t0 = std::chrono::steady_clock::now();
  Result r = S.exec(R"(
foreach(n one two three)
  execute_process(COMMAND sh -c "sleep 0.4; echo ${n} done" OUTPUT_VARIABLE o_${n} RESULT_VARIABLE rc
                  OUTPUT_STRIP_TRAILING_WHITESPACE)
  if(NOT rc EQUAL 0)
    message(FATAL_ERROR "${n} failed: ${rc}")
  endif()
  string(TOUPPER "${o_${n}}" up_${n})
endforeach()
message("checked")
message("${up_one}|${up_two}|${up_three}")
)",
                    "par.cmake");
  double el = seconds_since(t0);
  CHECK(r.ok());
  CHECK_EQ(c.out, "checked\nONE DONE|TWO DONE|THREE DONE\n");
  CHECK(el < 1.0);  // three 0.4 s commands at the same time
  std::printf("     three 0.4 s processes in %.2f s\n", el);
  // the three processes started before the first one committed; each check is a deferred block
  CHECK(tr.count("Start process") == 3);
  CHECK(tr.count("Defer block par.cmake:5 (if)") == 3);
  int third = -1, first_commit = -1;
  for (std::size_t i = 0; i < tr.lines.size(); ++i) {
    if (tr.lines[i] == "Start process par.cmake:3 (execute_process)") third = static_cast<int>(i);
    if (first_commit < 0 && tr.lines[i] == "Commit process par.cmake:3 (execute_process)") first_commit = static_cast<int>(i);
  }
  CHECK(third >= 0 && first_commit > third);
  if (fails) for (auto& l : tr.lines) std::printf("       %s\n", l.c_str());

  // a function call whose argument is pending is deferred whole; the next process does not wait for it
  c.out.clear();
  tr.lines.clear();
  t0 = std::chrono::steady_clock::now();
  r = S.exec(R"(
function(norm in out)
  string(STRIP "${in}" s)
  set(${out} "[${s}]" PARENT_SCOPE)
endfunction()
execute_process(COMMAND sh -c "sleep 0.3; echo ' a '" OUTPUT_VARIABLE raw)
norm("${raw}" N)
execute_process(COMMAND sh -c "sleep 0.3; echo b" OUTPUT_VARIABLE raw2 OUTPUT_STRIP_TRAILING_WHITESPACE)
message("${N} ${raw2}")
)",
             "call.cmake");
  el = seconds_since(t0);
  CHECK(r.ok());
  CHECK_EQ(c.out, "[a] b\n");
  CHECK(el < 0.55);
  CHECK(tr.index("Defer call call.cmake:7 (norm)") >= 0);
  CHECK(tr.index("Start process call.cmake:8 (execute_process)") < tr.index("Commit call call.cmake:7 (norm)"));
}

static void ordering() {
  State S;
  Captured c;
  c.attach(S);
  S.on_output = [&](int stream, const std::string& data) { c.out += (stream == 1 ? "1:" : "2:") + data; };
  std::string dir = temp_dir();
  S.set("D", dir);
  // uncaptured output is printed when the command commits: in program order
  Result r = S.exec(R"(
message("before")
execute_process(COMMAND sh -c "sleep 0.2; echo child-out; echo child-err >&2")
message("after")
)");
  CHECK(r.ok());
  CHECK_EQ(c.out, "before\n1:child-out\n2:child-err\nafter\n");

  // files: a process that writes a path, then a command that reads it; two processes on other paths run together
  c.out.clear();
  auto t0 = std::chrono::steady_clock::now();
  r = S.exec(R"(
execute_process(COMMAND sh -c "sleep 0.3; echo one > ${D}/a.txt")
execute_process(COMMAND sh -c "sleep 0.3; echo two > ${D}/b.txt")
file(READ ${D}/a.txt A)
execute_process(COMMAND cat ${D}/b.txt OUTPUT_VARIABLE B)
message("${A}${B}")
)");
  double el = seconds_since(t0);
  CHECK(r.ok());
  CHECK_EQ(c.out, "one\ntwo\n\n");
  CHECK(el < 0.55);

  // a value the task changes after a deferred command read it: the command sees the old one
  c.out.clear();
  r = S.exec(R"(
set(X a)
execute_process(COMMAND sh -c "sleep 0.1; echo p" OUTPUT_VARIABLE P OUTPUT_STRIP_TRAILING_WHITESPACE)
string(APPEND P "-${X}")
set(X b)
message("${P} ${X}")
)");
  CHECK(r.ok());
  CHECK_EQ(c.out, "p-a b\n");

  // a write after a read of a pending variable waits for the reader
  c.out.clear();
  r = S.exec(R"(
execute_process(COMMAND sh -c "sleep 0.1; echo 1" OUTPUT_VARIABLE N OUTPUT_STRIP_TRAILING_WHITESPACE)
set(L "${N}")
set(N 2)
message("${L} ${N}")
)");
  CHECK(r.ok());
  CHECK_EQ(c.out, "1 2\n");
}

// CMake stops at the first error: so does the graph, whatever ran ahead
static void failing() {
  State S;
  Captured c;
  c.attach(S);
  Trace tr;
  tr.attach(S);
  std::string dir = temp_dir();
  S.set("D", dir);
  auto t0 = std::chrono::steady_clock::now();
  Result r = S.exec(R"(
execute_process(COMMAND sh -c "sleep 0.1; exit 3" RESULT_VARIABLE rc)
if(rc)
  message(FATAL_ERROR "failed rc=${rc}")
endif()
execute_process(COMMAND sleep 5)
message("unreached")
file(WRITE ${D}/never.txt x)
)",
                    "fail.cmake");
  double el = seconds_since(t0);
  CHECK(!r.ok());
  CHECK_EQ(c.out, "CMake Error at fail.cmake:4 (message):\n  failed rc=3\n\n\n");
  CHECK(r.error.find("fail.cmake:4 (message): failed rc=3") != std::string::npos);
  std::string tmp;
  FILE* f = std::fopen((dir + "/never.txt").c_str(), "r");
  CHECK(!f);
  if (f) std::fclose(f);
  CHECK(el < 1.0);  // the sleep that started ahead was stopped
  CHECK(tr.count("Discard") >= 2);

  // a command that fails in program order waits for the earlier pending ones, which print first
  c.out.clear();
  r = S.exec(R"(
execute_process(COMMAND sh -c "sleep 0.1; echo x" OUTPUT_VARIABLE o OUTPUT_STRIP_TRAILING_WHITESPACE)
message("${o}")
nope_command()
message("unreached")
)",
             "late.cmake");
  CHECK(!r.ok());
  CHECK_EQ(c.out, "x\nCMake Error at late.cmake:4 (nope_command):\n  Unknown CMake command \"nope_command\".\n\n\n");

  // the earlier failure wins
  c.out.clear();
  r = S.exec(R"(
execute_process(COMMAND sh -c "sleep 0.1; echo" OUTPUT_VARIABLE o)
string(SUBSTRING "${o}" 5 1 bad)
nope_command()
)",
             "first.cmake");
  CHECK(!r.ok());
  CHECK(c.out.find("first.cmake:3 (string)") != std::string::npos);
  CHECK(c.out.find("nope_command") == std::string::npos);

  // COMMAND_ERROR_IS_FATAL fails at the command, in order
  c.out.clear();
  r = S.exec("execute_process(COMMAND false COMMAND_ERROR_IS_FATAL ANY)\nmessage(unreached)\n");
  CHECK(!r.ok());
  CHECK(r.error.find("Child return code: 1") != std::string::npos);
  CHECK(c.out.find("unreached") == std::string::npos);

  // SEND_ERROR in a deferred block: the task goes on, then fails
  c.out.clear();
  r = S.exec(R"(
execute_process(COMMAND sh -c "exit 1" RESULT_VARIABLE rc)
if(rc)
  message(SEND_ERROR "soft")
endif()
message("goes on")
)");
  CHECK(!r.ok());
  CHECK(c.out.find("soft") != std::string::npos && c.out.find("goes on") != std::string::npos);
}

static void processes() {
  State S;
  Captured c;
  c.attach(S);
  Result r = S.exec(R"(
execute_process(COMMAND printf "hello\nworld\n" COMMAND tr a-z A-Z COMMAND sort -r OUTPUT_VARIABLE o RESULTS_VARIABLE rs)
message("pipeline [${o}] ${rs}")
execute_process(COMMAND sh -c "echo out; echo err >&2; exit 3" OUTPUT_VARIABLE o ERROR_VARIABLE e RESULT_VARIABLE rc)
message("split [${o}] [${e}] ${rc}")
execute_process(COMMAND sh -c "echo out; echo err >&2" OUTPUT_VARIABLE m ERROR_VARIABLE m)
message("merged lines: ${m}")
execute_process(COMMAND /no/such/program RESULT_VARIABLE rc)
message("missing: ${rc}")
execute_process(COMMAND sleep 5 TIMEOUT 0.2 RESULT_VARIABLE rc)
message("timeout: ${rc}")
execute_process(COMMAND pwd WORKING_DIRECTORY /tmp OUTPUT_VARIABLE wd OUTPUT_STRIP_TRAILING_WHITESPACE)
message("wd: ${wd}")
execute_process(COMMAND cat INPUT_FILE /dev/null OUTPUT_VARIABLE empty)
message("input: [${empty}]")
)");
  CHECK(r.ok());
  CHECK_EQ(c.out,
           "pipeline [WORLD\nHELLO\n] 0;0;0\nsplit [out\n] [err\n] 3\nmerged lines: out\nerr\n\nmissing: No such file or directory\n"
           "timeout: Process terminated due to timeout\nwd: /tmp\ninput: []\n");
  // through cmake_language(CALL): it waits
  c.out.clear();
  r = S.exec("cmake_language(CALL execute_process COMMAND echo hi OUTPUT_VARIABLE h)\nmessage(${h})\n");
  CHECK(r.ok());
  CHECK_EQ(c.out, "hi\n\n");
}

static void failures() {
  State S;
  Captured c;
  c.attach(S);
  Result r = S.exec("nope_command()\nmessage(unreached)\n", "x.cmake");
  CHECK(!r.ok());
  CHECK(r.error.find("x.cmake:1 (nope_command): Unknown CMake command \"nope_command\".") != std::string::npos);
  CHECK(c.out.find("CMake Error at x.cmake:1 (nope_command):\n  Unknown CMake command \"nope_command\".") != std::string::npos);
  CHECK(c.out.find("unreached") == std::string::npos);
  r = S.exec("async(h x)\n");
  CHECK(!r.ok());  // async() is gone: the graph finds the concurrency
  r = S.exec("if(\n");
  CHECK(!r.ok());
  CHECK(r.error.find("not properly nested") != std::string::npos || r.error.find("missing ')'") != std::string::npos);
  r = S.exec("foreach(x a b)\n", "unclosed.cmake");
  CHECK(!r.ok());
  CHECK(r.error.find("is not closed") != std::string::npos);
  // SEND_ERROR goes on, then the task fails
  c.out.clear();
  r = S.exec("message(SEND_ERROR first)\nmessage(after)\n");
  CHECK(!r.ok());
  CHECK(c.out.find("after") != std::string::npos);
}

static void host_commands() {
  State S;
  Captured c;
  c.attach(S);
  std::vector<nfcast::cmake::TaskId> asked;
  S.def_command("ask", [&](Call& call) {
    asked.push_back(call.task());
    return Reply::suspend();
  });
  S.def_command("twice", [&](Call& call) {
    if (call.args().size() != 2) return Reply::error("twice(<out> <value>)");
    call.set(call.args()[0], call.args()[1] + call.args()[1]);
    return Reply::ok();
  });
  Result r = S.exec(R"(
twice(tw ab)
message("tw=${tw}")
function(q n)
  ask(ANSWER ${n})
  message("answer ${n}: ${ANSWER}")
endfunction()
)");
  CHECK(r.ok());
  CHECK_EQ(c.out, "tw=abab\n");
  nfcast::cmake::TaskId t1 = S.spawn_call("q", {"1"});
  nfcast::cmake::TaskId t2 = S.spawn_call("q", {"2"});
  S.run();
  CHECK(asked.size() == 2);
  CHECK(S.result(t1).status == Result::Waiting);
  if (asked.size() == 2) {
    S.task_set(asked[1], "ANSWER", "forty-two");
    S.resume(asked[1]);
    S.run();
    CHECK_EQ(c.out, "tw=abab\nanswer 2: forty-two\n");
    S.task_set(asked[0], "ANSWER", "yes");
    S.resume(asked[0]);
    Result r2 = S.wait(t1);
    CHECK(r2.ok());
    CHECK_EQ(c.out, "tw=abab\nanswer 2: forty-two\nanswer 1: yes\n");
    S.forget(t1);
    S.forget(t2);
  }
  // a host command (its effects are not known) waits for the pending commands
  c.out.clear();
  r = S.exec(R"(
execute_process(COMMAND sh -c "sleep 0.1; echo p" OUTPUT_VARIABLE P OUTPUT_STRIP_TRAILING_WHITESPACE)
twice(tw ${P})
message("${tw}")
)");
  CHECK(r.ok());
  CHECK_EQ(c.out, "pp\n");
  // a suspended command the host fails
  r = S.exec("ask(V)\nmessage(unreached)\n");
  CHECK(r.status == Result::Waiting);
  S.fail(asked.back(), "no answer");
  r = S.wait(r.task);
  CHECK(!r.ok());
  CHECK(r.error.find("no answer") != std::string::npos);
  CHECK(S.has_command("ASK"));
}

static void host_api() {
  State S;
  Captured c;
  c.attach(S);
  int reads = 0;
  std::string stored = "init";
  S.def_live("LIVE", [&] { ++reads; return stored; }, [&](const std::string& v) { stored = v; });
  S.def_live("RO", [] { return std::string("ro"); }, nullptr);
  S.set("HOSTVAR", "from host");
  Result r = S.exec(R"(
message("${LIVE} ${HOSTVAR} ${RO}")
set(LIVE changed)
function(shadow)
  set(LIVE local)
  message("shadowed: ${LIVE}")
endfunction()
shadow()
set(RESULT_OF_EXEC 7)
)");
  CHECK(r.ok());
  CHECK_EQ(c.out, "init from host ro\nshadowed: local\n");
  CHECK_EQ(stored, "changed");
  CHECK(reads >= 1);
  CHECK_EQ(S.get("RESULT_OF_EXEC").value_or("?"), "7");  // exec runs in the top scope
  r = S.exec("set(RO x)\n");
  CHECK(!r.ok());
  CHECK(r.error.find("read-only") != std::string::npos);

  // call: the result is what the function sends to its caller
  r = S.exec(R"(
function(add a b out)
  math(EXPR s "${a} + ${b}")
  set(${out} ${s} PARENT_SCOPE)
endfunction()
function(pair)
  set(first 1)
  set(second 2)
  return(PROPAGATE first second)
endfunction()
)");
  CHECK(r.ok());
  r = S.call("add", {"20", "22", "SUM"});
  CHECK(r.ok());
  CHECK(r.propagated.size() == 1 && r.propagated[0].first == "SUM" && r.propagated[0].second == std::string("42"));
  CHECK(!S.get("SUM"));  // the call ran in its own layer
  r = S.call("pair", {});
  CHECK(r.propagated.size() == 2 && r.propagated[1].second == std::string("2"));
  // exec's own return(PROPAGATE)
  r = S.exec("set(z 26)\nreturn(PROPAGATE z)\n");
  CHECK(r.ok() && r.propagated.size() == 1 && *r.propagated[0].second == "26");

  CHECK_EQ(S.expand("${HOSTVAR}-${LIVE}"), "from host-changed");
  S.set_cache("CV", "cached", "STRING", "doc");
  CHECK_EQ(S.get("CV").value_or("?"), "cached");
  CHECK(State::is_true("ON") && !State::is_true("x-NOTFOUND") && !State::is_true("maybe"));
  CHECK(State::split_list("a;b\\;c;[x;y];;d") == (std::vector<std::string>{"a", "b;c", "[x;y]", "d"}));
  CHECK(State::split_list("a;;b", true).size() == 3);
  // the fast path (no escape, no bracket) and the general one agree on the edges
  CHECK(State::split_list(";a;", true) == (std::vector<std::string>{"", "a", ""}));
  CHECK(State::split_list(";a;") == (std::vector<std::string>{"a"}));
  CHECK(State::split_list("a") == (std::vector<std::string>{"a"}));
  CHECK(State::split_list("", true).empty());
  // regex syntax as CMake reads it: a backslash inside [...] is a character, and ']' first in a set is a member
  r = S.exec(R"(set(hit "")
if("a/b" MATCHES "[/\\]")
  set(hit "${hit}1")
endif()
if("x\\y" MATCHES "^x[/\\]y$")
  set(hit "${hit}2")
endif()
if("]" MATCHES "[]a]")
  set(hit "${hit}3")
endif()
)");
  CHECK(r.ok());
  CHECK_EQ(S.get("hit").value_or("?"), "123");
  // string(JSON) on nfcpoly's reader: GET, TYPE, LENGTH, MEMBER, EQUAL, and errors through ERROR_VARIABLE
  r = S.exec(R"(set(j "{\"a\":[1,\"x\",{\"b\":true}],\"n\":null}")
string(JSON g GET "${j}" a 2 b)
string(JSON ty TYPE "${j}" a)
string(JSON len LENGTH "${j}" a)
string(JSON mem MEMBER "${j}" 1)
string(JSON s GET "${j}" a 1)
string(JSON eq EQUAL "${j}" "{\"a\":[1,\"x\",{\"b\":true}],\"n\":null}")
string(JSON bad ERROR_VARIABLE err GET "${j}" zz)
set(seen "${g}|${ty}|${len}|${mem}|${s}|${eq}|${bad}|${err}")
)");
  CHECK(r.ok());
  CHECK_EQ(S.get("seen").value_or("?"), "ON|ARRAY|3|n|x|TRUE||member \"zz\" not found");
  // build_command(): the make program when the generator set one, else the cmake --build form
  r = S.exec(R"(set(CMAKE_MAKE_PROGRAM "/usr/bin/ninja")
build_command(bc_with)
unset(CMAKE_MAKE_PROGRAM)
build_command(bc_without)
)");
  CHECK(r.ok());
  CHECK_EQ(S.get("bc_with").value_or("?"), "/usr/bin/ninja");
  CHECK_EQ(S.get("bc_without").value_or("?"), "cmake --build .");
  // CMake's own modules and the compile checks they run (skipped where no CMake modules are installed)
  if (S.get("CMAKE_ROOT").value_or("").size()) {
    r = S.exec(R"(project(hostcheck C CXX)
include(CheckIncludeFileCXX)
check_include_file_cxx(stdio.h HAVE_HOSTCHECK_STDIO)
check_include_file_cxx(no_such_header_here.h HAVE_HOSTCHECK_NOPE)
include(GNUInstallDirs)
set(seen "${HAVE_HOSTCHECK_STDIO}|${HAVE_HOSTCHECK_NOPE}|${CMAKE_INSTALL_LIBDIR}")
)");
    CHECK(r.ok());
    CHECK(S.get("seen").value_or("").compare(0, 2, "1|") == 0);
  }
  CHECK(State::split_list(";", true) == (std::vector<std::string>{"", ""}));
  CHECK(State::split_list(";").empty());
  CHECK_EQ(State::join_list({"a", "b;c"}), "a;b\\;c");
}

static void shared_state() {
  State S;
  Captured c;
  c.attach(S);
  // properties and the cache are shared, live, between tasks: a mailbox (the producer runs first: one slice is enough)
  Result r = S.exec(R"(
function(producer)
  foreach(i RANGE 1 3)
    set_property(GLOBAL APPEND PROPERTY MAILBOX "msg${i}")
  endforeach()
  set(DONE ON CACHE INTERNAL "")
endfunction()
function(consumer)
  set(seen "")
  while(NOT DONE)
    get_property(box GLOBAL PROPERTY MAILBOX)
    if(box)
      list(POP_FRONT box m)
      set_property(GLOBAL PROPERTY MAILBOX "${box}")
      list(APPEND seen ${m})
    endif()
  endwhile()
  get_property(box GLOBAL PROPERTY MAILBOX)
  list(APPEND seen ${box})
  set(SEEN "${seen}" PARENT_SCOPE)
endfunction()
)");
  CHECK(r.ok());
  nfcast::cmake::TaskId prod = S.spawn_call("producer", {});
  nfcast::cmake::TaskId cons = S.spawn_call("consumer", {});
  CHECK(!S.run());
  Result rc = S.result(cons);
  CHECK(rc.ok() && S.result(prod).ok());
  CHECK(rc.propagated.size() == 1 && rc.propagated[0].second == std::string("msg1;msg2;msg3"));

  CHECK_EQ(S.get_property(nfcast::cmake::PropScope::Global, "", "MAILBOX").value_or("?"), "msg1;msg2;msg3");
  S.forget(cons);
  S.forget(prod);

  // targets made by any task are in the one project
  nfcast::cmake::TaskId a = S.spawn("add_library(liba STATIC liba.c)\n");
  nfcast::cmake::TaskId b = S.spawn("add_library(libb STATIC libb.c)\n");
  S.run();
  S.forget(a);
  S.forget(b);
  CHECK(S.targets() == (std::vector<std::string>{"liba", "libb"}));
  CHECK_EQ(S.get_property(nfcast::cmake::PropScope::Target, "libb", "TYPE").value_or("?"), "STATIC_LIBRARY");
  S.set_property(nfcast::cmake::PropScope::Target, "liba", "FROM_HOST", "x");
  r = S.exec("get_target_property(v liba FROM_HOST)\nmessage(${v})\n");
  CHECK(r.ok());
  CHECK(c.out.find("x\n") != std::string::npos);
}

static void snapshots() {
  State S;
  Captured c;
  c.attach(S);
  // a spawned task sees the variables as they were when it started; its PARENT_SCOPE goes to its result
  S.set("X", "before");
  nfcast::cmake::TaskId t = S.spawn("message(\"X=${X}\")\nset(Y sent PARENT_SCOPE)\n");
  S.set("X", "after");
  Result r = S.wait(t);
  CHECK(r.ok());
  CHECK_EQ(c.out, "X=before\n");
  CHECK(r.propagated.size() == 1 && r.propagated[0].first == "Y");
  CHECK_EQ(S.get("X").value_or("?"), "after");
  S.forget(t);
}

static void spawned() {
  State S;
  Captured c;
  c.attach(S);
  S.set_slice(1);
  nfcast::cmake::TaskId a = S.spawn("message(a1)\nmessage(a2)\nset(V a PARENT_SCOPE)\n", "a.cmake");
  nfcast::cmake::TaskId b = S.spawn("message(b1)\nmessage(b2)\n", "b.cmake");
  CHECK(S.tasks().size() == 2);
  CHECK(!S.run());
  CHECK_EQ(c.out, "a1\nb1\na2\nb2\n");  // one command per turn
  Result ra = S.result(a);
  CHECK(ra.ok() && ra.propagated.size() == 1 && ra.propagated[0].first == "V");
  CHECK(!S.get("V"));
  S.forget(a);
  S.forget(b);
  CHECK(S.tasks().empty());
}

static void deep_recursion() {
  State S;
  Captured c;
  c.attach(S);
  // calls do not use the C stack: 900 nested function calls
  Result r = S.exec(R"(
function(down n)
  if(n GREATER 0)
    math(EXPR m "${n} - 1")
    down(${m})
  else()
    message("bottom")
  endif()
endfunction()
down(900)
function(forever)
  forever()
endfunction()
forever()
)");
  CHECK(!r.ok());
  CHECK(c.out.find("bottom\n") == 0);
  CHECK(r.error.find("Maximum recursion depth") != std::string::npos);
}

// The compiler and system variables project() sets, and file(CHMOD) with explicit and recursive permissions.
static void presets_and_chmod() {
  std::string dir = temp_dir();
  State S(dir, dir + "/bin");
  Result r = S.exec("project(P CXX)\nset(id \"${CMAKE_CXX_COMPILER_ID}\")\nset(sys \"${CMAKE_SYSTEM_NAME}\")");
  CHECK(r.ok());
  std::string id = S.get("id").value_or("");
  CHECK(id == "GNU" || id == "Clang" || id == "MSVC");
  CHECK(S.get("CMAKE_CXX_COMPILER_VERSION").value_or("").find('.') != std::string::npos);
  CHECK(S.get("sys").value_or("") == "Linux" || S.get("sys").value_or("") == "Darwin" || S.get("sys").value_or("") == "Windows");
#if defined(__unix__) || defined(__APPLE__)
  std::string f = dir + "/f.txt", sub = dir + "/tree";
  Result w = S.exec("file(WRITE \"" + f + "\" x)\nfile(MAKE_DIRECTORY \"" + sub + "/a\")\nfile(WRITE \"" + sub + "/a/g\" y)");
  CHECK(w.ok());
  Result c = S.exec("file(CHMOD \"" + f + "\" PERMISSIONS OWNER_READ OWNER_WRITE)");
  CHECK(c.ok());
  struct stat st;
  CHECK(stat(f.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);
  Result rc = S.exec("file(CHMOD_RECURSE \"" + sub + "\" DIRECTORY_PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE FILE_PERMISSIONS OWNER_READ GROUP_READ WORLD_READ)");
  CHECK(rc.ok());
  CHECK(stat((sub + "/a/g").c_str(), &st) == 0 && (st.st_mode & 0777) == 0444);
  CHECK(stat(sub.c_str(), &st) == 0 && (st.st_mode & 0777) == 0700);
  CHECK(stat((sub + "/a").c_str(), &st) == 0 && (st.st_mode & 0777) == 0700);
  Result bad = S.exec("file(CHMOD \"" + f + "\" PERMISSIONS NOT_A_BIT)");
  CHECK(!bad.ok());
#endif
  std::printf("presets and chmod done\n");
}

int main() {
  presets_and_chmod();
  parallel();
  ordering();
  failing();
  snapshots();
  processes();
  failures();
  host_commands();
  host_api();
  shared_state();
  spawned();
  deep_recursion();
  std::printf("%d/%d checks passed\n", checks - fails, checks);
  return fails ? 1 : 0;
}
