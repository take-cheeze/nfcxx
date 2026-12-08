// gc7000 check: each shader of a yakogl table (scripts/gc7000-yakogl-table.rb) compiled to SPIR-V and run three
// ways on the same random inputs: the SPIR-V itself (the reference), Mesa's GC7000 program from the table on the
// simulator, and ours on the simulator (docs/notes/gc7000.md, "Checking a compiler without a GPU").
#include "check.hpp"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>

#include "codegen.hpp"
#include "isa.hpp"
#include "interp.hpp"
#include "pipeline.hpp"
#include "sim.hpp"
#include "spirv.hpp"

namespace gc7000 {

static const int RUNS = 8;

// Run every seed; "" when all agree, else the first difference.
static std::string compare_runs(const spv::Module &m, const Compiled &c, bool all_outputs = false) {
  int compared = 0;
  for (int seed = 1; seed <= RUNS; seed++) {
    Env env = make_env(m, (uint32_t)seed);
    Result ref = interpret(m, env);
    if (!ref.error.empty()) return "reference: " + ref.error;
    if (ref.undefined) continue;  // any output is right
    compared++;
    Result got = simulate(c, env, ref);
    std::string why;
    if (!same(ref, got, why)) return "seed " + std::to_string(seed) + ": " + why;
    // ours must give every output the reference has (Mesa's row may leave out ones nothing reads)
    if (all_outputs && got.error.empty() && !ref.killed)
      for (auto &o : ref.out)
        if (!got.out.count(o.first) && o.first != "gl_PointSize") return "no output " + o.first;
  }
  if (!compared) return "every run divides by zero";
  return "";
}

// the reason with numbers and names taken out, so that reasons can be counted
static std::string kind(const std::string &why) {
  std::string r;
  bool skip = false;
  for (size_t i = 0; i < why.size(); i++) {
    char ch = why[i];
    if (ch == ':' && r.compare(0, 4, "seed") == 0 && r.size() < 9) {
      r.clear();
      continue;
    }
    if (isdigit((unsigned char)ch)) {
      if (!skip) r += '#';
      skip = true;
      continue;
    }
    skip = false;
    r += ch;
  }
  size_t a = r.find_first_not_of(' ');
  r = a == std::string::npos ? r : r.substr(a);
  if (r.size() > 70) r.resize(70);
  return r;
}

int cmd_check(int argc, char **argv) {
  bool verbose = false, ours = true, emit = false;
  std::string dir;
  std::vector<std::string> only;
  for (int i = 0; i < argc; i++) {
    if (!strcmp(argv[i], "-v")) verbose = true;
    else if (!strcmp(argv[i], "--mesa-only")) ours = false;
    else if (!strcmp(argv[i], "--emit")) emit = verbose = true;
    else if (dir.empty()) dir = argv[i];
    else only.push_back(argv[i]);
  }
  if (dir.empty()) return fprintf(stderr, "usage: gc7000 check [-v] [--mesa-only] [--emit] TABLE_DIR [NAME...]\n"), 2;
  std::vector<Compiled> rows;
  std::string err;
  if (!read_index(dir + "/index.txt", rows, err)) return fprintf(stderr, "gc7000: %s\n", err.c_str()), 2;
  int total = 0, front = 0, refbad = 0, mesa_ok = 0, ours_ok = 0, ours_refused = 0, ours_wrong = 0, mesa_bad = 0;
  std::map<std::string, int> mesa_why, ours_why, refused_why;
  for (const Compiled &row : rows) {
    if (row.key != 0) continue;  // the front-face-flipped twins: the same source, a GC7000 detail of Mesa's
    if (!only.empty()) {
      bool want = false;
      for (auto &o : only) want |= row.name.find(o) != std::string::npos;
      if (!want) continue;
    }
    total++;
    std::ifstream f(dir + "/src/" + row.sha + ".glsl");
    std::stringstream ss;
    ss << f.rdbuf();
    std::vector<uint32_t> words;
    spv::Module m;
    if (!glsl_to_spirv(ss.str(), row.frag, words, err) || !spv::read(words, m, err)) {
      front++;
      if (verbose) printf("%-44s front end: %s\n", row.name.c_str(), err.c_str());
      continue;
    }
    {
      Env env = make_env(m, 1);
      Result ref = interpret(m, env);
      if (!ref.error.empty()) {
        refbad++;
        if (verbose) printf("%-44s reference: %s\n", row.name.c_str(), ref.error.c_str());
        continue;
      }
    }
    std::string mw = compare_runs(m, row);
    if (mw.empty()) mesa_ok++;
    else mesa_bad++, mesa_why[kind(mw)]++;
    std::string line = "mesa " + std::string(mw.empty() ? "agrees" : "DIFFERS (" + mw + ")");
    if (ours) {
      Compiled mine;
      std::string why;
      if (!compile(m, row.frag, mine, why)) {
        ours_refused++, refused_why[kind(why)]++;
        line += "; ours refused: " + why;
      } else {
        mine.name = row.name, mine.sha = row.sha;
        std::string ow = compare_runs(m, mine, true);
        if (ow.empty()) ours_ok++, line += "; ours agrees";
        else ours_wrong++, ours_why[kind(ow)]++, line += "; ours DIFFERS (" + ow + ")";
        if (emit) {
          line += "\n" + write(mine);
          for (size_t i = 0; i + 3 < mine.code.size(); i += 4) {
            Inst in;
            if (!decode(from_dwords(&mine.code[i]), in)) line += "    " + disasm(in) + "\n";
          }
        }
      }
    }
    if (verbose) printf("%-44s %s\n", row.name.c_str(), line.c_str());
  }
  printf("shaders %d (the front-face twins left out)\n", total);
  printf("  front end (rewrite, glslang, spirv-opt) refused:  %d\n", front);
  printf("  reference cannot run them:                        %d\n", refbad);
  printf("  Mesa's program on the simulator agrees:           %d\n", mesa_ok);
  printf("  Mesa's program on the simulator differs or stops: %d\n", mesa_bad);
  for (auto &[k, n] : mesa_why) printf("      %4d  %s\n", n, k.c_str());
  if (ours) {
    printf("  ours agrees:                                      %d\n", ours_ok);
    printf("  ours differs or stops:                            %d\n", ours_wrong);
    for (auto &[k, n] : ours_why) printf("      %4d  %s\n", n, k.c_str());
    printf("  ours refused:                                     %d\n", ours_refused);
    for (auto &[k, n] : refused_why) printf("      %4d  %s\n", n, k.c_str());
  }
  return ours_wrong ? 1 : 0;
}

}  // namespace gc7000
