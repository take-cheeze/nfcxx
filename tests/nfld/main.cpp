#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <map>
#include <regex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include <cstring>
extern int common_like;
extern "C" int weak_missing(void) __attribute__((weak));
int from_b(int);
extern thread_local std::string tls_name;
extern thread_local int tls_int;
static thread_local long local_tls = 7;
inline int shared_inline(int x) { static int calls = 0; return x + ++calls; }
int b_shared(int);
struct Init { Init() { puts("ctor"); } ~Init() { puts("dtor"); } } init;
extern "C" int early_order[];
extern "C" int early_count;
__attribute__((constructor(200))) static void c200() { early_order[early_count++] = 200; }
extern int sect_a __attribute__((section("mysect")));
int sect_a = 11;
extern int start_ asm("__start_mysect"), stop_ asm("__stop_mysect");
int main(int argc, char **argv) {
  std::map<std::string, int> m{{"x", 1}, {"y", 2}};
  try { from_b(-1); } catch (const std::runtime_error &e) { std::cout << "caught " << e.what() << "\n"; }
  std::atomic<int> total{0};
  std::vector<std::thread> ts;
  for (int i = 0; i < 4; i++) ts.emplace_back([&, i] { tls_name += std::to_string(i); tls_int += i; local_tls += i; total += tls_int + (int)local_tls + (int)tls_name.size(); });
  for (auto &t : ts) t.join();
  std::cout << total << " " << tls_name << " " << tls_int << " " << local_tls << "\n";
  std::cout << shared_inline(1) << b_shared(1) << shared_inline(1) << " " << (weak_missing ? 1 : 0) << " " << common_like << "\n";
  std::cout << std::regex_replace(std::string("a1b22"), std::regex("[0-9]+"), "#") << " " << std::sin(1.0) << " " << std::pow(2.0, 0.5) << "\n";
  int n = 0; for (int *p = &start_; p < &stop_; p++) n += *p;
  std::cout << "mysect " << n << " order " << early_order[0] << early_order[1] << "\n";
  void *(*mc)(void *, const void *, size_t) = memcpy; char buf[4] = ""; mc(buf, "abc", 4); printf("%s %s\n", buf, mc == (void *(*)(void *, const void *, size_t))&memcpy ? "same" : "differs");
  try { std::vector<int>().at(3); } catch (std::out_of_range &) { puts("range"); }
  return (int)m.size();
}
