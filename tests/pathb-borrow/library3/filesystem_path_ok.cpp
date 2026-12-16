// EXIT: 0
// std::filesystem::path: construction from a string and a literal, operator/ and operator/=, string(), parent_path(),
// filename(), extension(), and the filesystem queries and operations that take paths.
#include <cstdint>
#include <filesystem>
#include <string>
namespace fs = std::filesystem;
static int work(const std::string &dir, const std::string &name) {
  fs::path p(dir);
  p /= name;
  fs::path q = p / "sub";
  fs::path lit("a.txt");
  std::string s = p.string();
  fs::path par = p.parent_path();
  fs::path fn = p.filename();
  fs::path ext = lit.extension();
  fs::create_directories(par);
  bool ex = fs::exists(p);
  bool dir_q = fs::is_directory(q);
  fs::remove(q);
  std::uintmax_t sz = ex ? fs::file_size(p) : 0;
  fs::path moved = std::move(q);
  moved = p;
  return (int)s.size() + (int)ext.string().size() + (dir_q ? 1 : 0) + (int)sz + (int)fn.string().size() +
         (moved == p ? 1 : 0) + (p.empty() ? 1 : 0) + (int)p.c_str()[0];
}
int main() { return work("/tmp", "x") > 100 ? 1 : 0; }
