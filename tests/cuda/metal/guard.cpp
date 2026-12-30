// Two local statics in a function of a shared library nfcxx builds, where __cxa_guard_acquire is the system's (an executable
// links the front end's own). It writes a guard of 8 bytes; guards of 4 left the second static unbuilt. guard_main.cpp calls it.
volatile int seven = 7;   // read at run time, so that no constructor is done at compile time

struct S {
  int v;
  S() : v(seven) {}
};

extern "C" int two_statics(void) {
  static S a;
  static S b;
  return a.v * 10 + b.v;
}
