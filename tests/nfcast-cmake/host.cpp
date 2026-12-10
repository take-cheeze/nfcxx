// nfcast-cmake's host API and its tasks: async/await, the layered variables an async task sees, execute_process running
// while other tasks go on, host commands that suspend, live variables, properties and the cache shared between tasks.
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

static void async_await() {
  State S;
  Captured c;
  c.attach(S);
  Result r = S.exec(R"(
function(worker name n out)
  set(acc "")
  foreach(i RANGE 1 ${n})
    string(APPEND acc "${name}${i} ")
    message("${name} ${i}")
    yield()
  endforeach()
  set(${out} "${acc}" PARENT_SCOPE)
endfunction()
async(ha worker a 3 RA)
async(hb worker b 2 RB)
message("spawned")
await(${ha} ${hb})
message("RA=${RA}| RB=${RB}|")
)");
  CHECK(r.ok());
  // round robin: the main task runs until await, then the workers alternate at each yield()
  CHECK_EQ(c.out, "spawned\na 1\nb 1\na 2\nb 2\na 3\nRA=a1 a2 a3 | RB=b1 b2 |\n");
}

static void snapshots() {
  State S;
  Captured c;
  c.attach(S);
  Result r = S.exec(R"(
set(X before)
set(Y kept)
function(show)
  yield()
  message("task sees X=${X} Y=${Y} Z='${Z}'")
  set(X task-local)
  set(Y "sent" PARENT_SCOPE)
endfunction()
async(h show)
set(X after)
set(Z new)
unset(Y)
await(${h})
message("main X=${X} Y=${Y}")
)");
  CHECK(r.ok());
  // the task keeps the values of when it started; its own set() stays in its layer; PARENT_SCOPE arrives at await
  CHECK_EQ(c.out, "task sees X=before Y=kept Z=''\nmain X=after Y=sent\n");

  // a task started inside a function sees the function's layer (and below) as it was
  c.out.clear();
  r = S.exec(R"(
function(outer)
  set(L "function layer")
  async(h show2)
  set(L changed)
  await(${h})
endfunction()
function(show2)
  message("L=${L}")
endfunction()
outer()
)");
  CHECK(r.ok());
  CHECK_EQ(c.out, "L=function layer\n");
}

static void processes() {
  State S;
  Captured c;
  c.attach(S);
  auto t0 = std::chrono::steady_clock::now();
  Result r = S.exec(R"(
function(run tag secs out)
  execute_process(COMMAND sh -c "sleep ${secs}; echo ${tag} done" OUTPUT_VARIABLE o RESULT_VARIABLE rc
                  OUTPUT_STRIP_TRAILING_WHITESPACE)
  set(${out} "${o} rc=${rc}" PARENT_SCOPE)
endfunction()
async(h1 run one 0.4 O1)
async(h2 run two 0.4 O2)
async(h3 run three 0.4 O3)
set(ticks 0)
message("main goes on")
await(${h1} ${h2} ${h3})
message("${O1}|${O2}|${O3}")
)");
  double el = seconds_since(t0);
  CHECK(r.ok());
  CHECK_EQ(c.out, "main goes on\none done rc=0|two done rc=0|three done rc=0\n");
  CHECK(el < 1.0);  // three 0.4 s commands ran at the same time
  std::printf("     three 0.4 s processes in %.2f s\n", el);

  c.out.clear();
  r = S.exec(R"(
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

  c.out.clear();
  r = S.exec("execute_process(COMMAND false COMMAND_ERROR_IS_FATAL ANY)\nmessage(unreached)\n");
  CHECK(!r.ok());
  CHECK(r.error.find("Child return code: 1") != std::string::npos);
  CHECK(c.out.find("unreached") == std::string::npos);
}

static void failures() {
  State S;
  Captured c;
  c.attach(S);
  Result r = S.exec(R"(
function(bad)
  message(FATAL_ERROR "bad things")
endfunction()
function(good out)
  set(${out} fine PARENT_SCOPE)
endfunction()
async(h1 bad)
async(h2 good G)
await(${h1} ${h2} ERROR_VARIABLE why)
message("G=${G} why=${why}")
async(h3 good G2)
await(${h3} ERROR_VARIABLE why2)
if(NOT DEFINED why2)
  message("no error")
endif()
)");
  CHECK(r.ok());
  CHECK(c.out.find("G=fine why=<string>:3 (message): bad things") != std::string::npos);
  CHECK(c.out.find("no error") != std::string::npos);

  c.out.clear();
  r = S.exec("async(h nope_command)\nawait(${h})\nmessage(unreached)\n", "x.cmake");
  CHECK(!r.ok());
  CHECK(r.error.find("awaited task failed: x.cmake:1 (nope_command): Unknown CMake command \"nope_command\".") != std::string::npos);
  CHECK(c.out.find("CMake Error at x.cmake:1 (nope_command):\n  Unknown CMake command \"nope_command\".") != std::string::npos);

  r = S.exec("await(task-99999)\n");
  CHECK(!r.ok());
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
async(h1 q 1)
async(h2 q 2)
await(${h1} ${h2})
message("both answered")
)");
  CHECK(r.status == Result::Waiting);
  CHECK_EQ(c.out, "tw=abab\n");
  CHECK(asked.size() == 2);
  if (asked.size() == 2) {
    S.task_set(asked[1], "ANSWER", "forty-two");
    S.resume(asked[1]);
    S.run();
    CHECK_EQ(c.out, "tw=abab\nanswer 2: forty-two\n");
    S.task_set(asked[0], "ANSWER", "yes");
    S.resume(asked[0]);
    Result r2 = S.wait(r.task);
    CHECK(r2.ok());
    CHECK_EQ(c.out, "tw=abab\nanswer 2: forty-two\nanswer 1: yes\nboth answered\n");
    S.forget(r.task);
  }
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
  CHECK_EQ(State::join_list({"a", "b;c"}), "a;b\\;c");
}

static void shared_state() {
  State S;
  Captured c;
  c.attach(S);
  // properties and the cache are shared, live, between tasks: a mailbox
  Result r = S.exec(R"(
function(producer)
  foreach(i RANGE 1 3)
    set_property(GLOBAL APPEND PROPERTY MAILBOX "msg${i}")
    yield()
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
    yield()
  endwhile()
  get_property(box GLOBAL PROPERTY MAILBOX)
  list(APPEND seen ${box})
  set(SEEN "${seen}" PARENT_SCOPE)
endfunction()
async(c consumer)
async(p producer)
await(${p} ${c})
message("consumer saw: ${SEEN}")
)");
  CHECK(r.ok());
  CHECK_EQ(c.out, "consumer saw: msg1;msg2;msg3\n");
  CHECK_EQ(S.get_property(nfcast::cmake::PropScope::Global, "", "MAILBOX").value_or("?"), "");  // the consumer emptied it

  // targets made by any task are in the one project
  r = S.exec(R"(
function(mk name)
  add_library(${name} STATIC ${name}.c)
endfunction()
async(a mk liba)
async(b mk libb)
await(${a} ${b})
)");
  CHECK(r.ok());
  CHECK(S.targets() == (std::vector<std::string>{"liba", "libb"}));
  CHECK_EQ(S.get_property(nfcast::cmake::PropScope::Target, "libb", "TYPE").value_or("?"), "STATIC_LIBRARY");
  S.set_property(nfcast::cmake::PropScope::Target, "liba", "FROM_HOST", "x");
  r = S.exec("get_target_property(v liba FROM_HOST)\nmessage(${v})\n");
  CHECK(r.ok());
  CHECK(c.out.find("x\n") != std::string::npos);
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

int main() {
  async_await();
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
