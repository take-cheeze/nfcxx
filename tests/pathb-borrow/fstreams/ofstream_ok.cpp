// EXIT: 0
// An ofstream built from a path, written with << and as a counted read (write), flushed with std::flush and std::endl,
// positioned and closed; std::cout, std::cerr and std::clog take the same inserters and manipulators.
#include <fstream>
#include <iostream>
#include <string>
static int put(const std::string &path, const char *data, long n) {
  std::ofstream o(path, std::ios::out | std::ios::trunc);
  if (!o.is_open()) return -1;
  o.write(data, n);
  o << "n=" << 3 << ' ' << 1.5 << std::endl;
  o << std::flush;
  o.flush();
  o.seekp(0, std::ios::beg);
  long p = (long)o.tellp();
  o.close();
  return o.good() ? (int)p : -2;
}
int main() {
  char buf[8] = {'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h'};
  std::cout << "hi " << std::string("there") << std::endl;
  std::cerr << "warn\n";
  std::clog << 7 << std::flush;
  return put("/nonexistent/x", buf, 8) < 0 ? 0 : 1;
}
