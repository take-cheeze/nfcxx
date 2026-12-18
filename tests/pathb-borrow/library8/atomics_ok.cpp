// EXIT: 0
// The size-suffixed __atomic builtins of std::atomic<bool>, <char>, <short>, <int> and <long> over globals; a thread_local object with a
// destructor registers it with __cxa_thread_atexit.
#include <atomic>
#include <string>
static std::atomic<bool> g_flag{false};
static std::atomic<char> g_c{0};
static std::atomic<short> g_s{0};
static std::atomic<long> g_l{0};
static thread_local std::string t_name;
static int f() {
  g_flag.store(true);
  g_c.store(3);
  g_s.fetch_add(2);
  g_l.store(5);
  g_l.fetch_sub(1);
  long old = g_l.exchange(9);
  t_name = "x";
  return (int)old + (int)g_c.load() + (int)g_s.load() + (g_flag.load() ? 1 : 0) + (int)t_name.size() - 4 - 3 - 2 - 1 - 1;
}
int main() { return f(); }
