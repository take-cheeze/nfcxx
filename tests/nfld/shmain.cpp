// The program of shlib.cpp
#include <cstdio>
#include <iostream>
#include <thread>
#include <typeinfo>
#include <unistd.h>
#include "shlib.h"
int overridden(void) { return 2; }
extern "C" int program_supplies(int x) { return x * 1000; }
struct Derived : Base { Derived() { id = 2; } void hello() const override { Base::hello(); std::printf("Derived\n"); } };
static Fn const pointer = overridden_c; // (data that holds the address of a library's function)
static const char *const *names = table;
extern char **environ;
int main() {
  std::printf("%d %d %d\n", calls_overridden(), calls_back(3), through_pointers(1) + through_pointers(2));
  int after = bump();
  counter += 5;
  std::printf("%d %d %d %d\n", after, counter, counter_alias, counter_address() == &counter);
  std::printf("%d %d %d\n", pointer == function_address(), pointer == overridden_c, pointer());
  std::printf("%s %s %d\n", names[1], table[2], resolved());
  int in_thread = 0;
  lib_tls += 1000;
  std::thread([&] { lib_tls += 5; in_thread = tls_sum() + lib_tls; }).join();
  std::printf("%d %d\n", in_thread, tls_sum());
  try { thrower(1); } catch (const std::exception &e) { std::printf("%s %d\n", e.what(), typeid(e) == typeid(Error)); }
  std::printf("%d\n", catches([] { throw Error("abc"); }));
  Derived d; const Base *b = &d; b->hello();
  std::cout << "cout " << (environ != nullptr) << " " << (dynamic_cast<const Derived *>(b) != nullptr) << std::endl;
  std::fprintf(stdout, "stdout\n");
  return 0;
}
