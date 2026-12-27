// A table whose constant evaluation is given up part way (it is then initialized at run time): the front end crashed (flatbuffers)
#include <string>
struct option { std::string a, b, c, d; };
#define R1 {"o", "", "PATH", "Prefix PATH to all generated files."}, {"", "version", "", "Print the version."},
#define R8 R1 R1 R1 R1
static const option table[] = {R8 R8 R8 R8};
int main() {
  int bad = sizeof table / sizeof *table != 32;
  for (int i = 0; i < 32; i++) bad += table[i].d != (i % 2 ? "Print the version." : "Prefix PATH to all generated files.");
  return bad;
}
