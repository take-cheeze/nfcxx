// A shared library: what the program shares with it by name, thread-local variables of each model, an IFUNC, hidden and
// protected names, constructors, weak and undefined names.
#include <cstdio>
#include <stdexcept>
#include <string>
#include "shlib.h"
int counter = 10;
extern int counter_alias __attribute__((weak, alias("counter")));
const char *const table[3] = {"zero", "one", "two"};
thread_local int lib_tls = 3;
static thread_local int own_tls = 100;
static thread_local int own_tls2 = 200;
__attribute__((tls_model("initial-exec"))) thread_local int fast_tls = 7;
__attribute__((visibility("hidden"))) thread_local int hidden_tls = 20;
__attribute__((visibility("hidden"))) int hidden_data = 5;
__attribute__((visibility("hidden"))) int hidden_function(int x) { return x + hidden_data; }
__attribute__((visibility("protected"))) int guarded(void) { return 1; }
int overridden(void) { return 1; }
int calls_overridden(void) { return overridden() * 10 + guarded(); }
void Base::hello() const { std::printf("Base %d\n", id); }
Base::~Base() {}
void thrower(int x) { if (x > 0) throw Error("from the library"); }
int catches(void (*f)()) { try { f(); } catch (const Error &e) { return (int)std::string(e.what()).size(); } return -1; }
int bump(void) { counter++; counter_alias++; return counter; }
int *counter_address(void) { return &counter; }
int tls_sum(void) { lib_tls++; own_tls++; own_tls2++; fast_tls++; hidden_tls++; return lib_tls + own_tls + own_tls2 + fast_tls + hidden_tls; }
extern "C" {
static int seven(void) { return 7; }
__attribute__((visibility("hidden"))) int (*choose(void))(void) { return seven; }
int resolved(void) __attribute__((ifunc("choose")));
__attribute__((visibility("hidden"))) int (*choose2(void))(void) { return seven; }
__attribute__((visibility("hidden"))) int resolved_hidden(void) __attribute__((ifunc("choose2")));
int program_supplies(int);
extern int nobody_has __attribute__((weak));
}
int calls_back(int x) { return program_supplies(x) + resolved() + resolved_hidden() + (&nobody_has != nullptr) + hidden_function(x); }
Fn function_address(void) { return overridden_c; }
extern "C" int overridden_c(void) { return 40; }
static int (*const pointers[])(int) = {hidden_function, program_supplies};
int through_pointers(int x) { return pointers[x & 1](x); }
struct Loud { Loud() { std::puts("library in"); } ~Loud() { std::puts("library out"); } } loud;
