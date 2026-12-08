// build/gc7000: the GC7000 instruction set tool (docs/notes/gc7000.md).
//
//   gc7000 dis DWORD...           print the text form of each four dwords (hex, 0x optional)
//   gc7000 asm [FILE]             assemble the text form (one instruction a line; a line starting with '#' or ';'
//                                 is a comment) and print four dwords a line
//   gc7000 corpus [-v] FILE...    every `static CODE_*: [u32; N] = [...]` array of the files (yakogl's generated
//                                 Rust tables): decode each instruction, encode it back, print it, assemble the
//                                 text, and count what does not come back as the same word. Exit 1 if any.
//                                 --flips also flips each of the 128 bits of every instruction in turn: a flipped
//                                 word that decodes must print a different text, which must assemble back to it.
//   gc7000 rewrite vert|frag FILE GLSL ES 1.00/3.00 rewritten as 3.10 for glslang's SPIR-V output (glsl.hpp)
//   gc7000 compile vert|frag FILE compile GLSL (glslang and spirv-opt, then codegen.hpp) and print the stage's
//                                 block as yakogl's table has it (shader.hpp) and the program's text form
//   gc7000 etna-shc vert|frag in.spv [ids]
//                                 yakogl's etna_shc command line and JSON, for its gen_shader_table.py (etna.hpp)
//   gc7000 check [-v] [--mesa-only] [--emit] TABLE_DIR [NAME...]
//                                 run each shader of a converted yakogl table three ways (check.hpp)
#include "check.hpp"
#include "etna.hpp"
#include "codegen.hpp"
#include "glsl.hpp"
#include "isa.hpp"
#include "pipeline.hpp"
#include "spirv.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

using namespace gc7000;

static int usage() {
  fprintf(stderr, "usage: gc7000 dis DWORD... | gc7000 asm [FILE] | gc7000 corpus [-v] FILE... |\n"
                  "       gc7000 rewrite vert|frag FILE | gc7000 compile vert|frag FILE |\n"
                  "       gc7000 etna-shc vert|frag in.spv [ids] |\n"
                  "       gc7000 check [-v] [--mesa-only] [--emit] TABLE_DIR [NAME...]\n");
  return 2;
}

static std::string hex4(const uint32_t d[4]) {
  char b[64];
  snprintf(b, sizeof b, "%08x %08x %08x %08x", d[0], d[1], d[2], d[3]);
  return b;
}

static int cmd_dis(int argc, char **argv) {
  if (argc % 4) return fprintf(stderr, "gc7000: dis wants a multiple of four dwords\n"), 2;
  int bad = 0;
  for (int i = 0; i < argc; i += 4) {
    uint32_t d[4];
    for (int k = 0; k < 4; k++) d[k] = (uint32_t)strtoul(argv[i + k], nullptr, 16);
    Inst in;
    int r = decode(from_dwords(d), in);
    if (r) {
      bad++;
      printf("; %s: %s\n", hex4(d).c_str(), r == -1 ? "no instruction matches" : "ambiguous");
    } else {
      printf("%s\n", disasm(in).c_str());
    }
  }
  return bad ? 1 : 0;
}

static int cmd_asm(std::istream &is) {
  std::string line;
  int ln = 0, bad = 0;
  while (std::getline(is, line)) {
    ln++;
    size_t a = line.find_first_not_of(" \t");
    if (a == std::string::npos || line[a] == '#' || line[a] == ';') continue;
    Inst in;
    std::string err;
    if (!assemble(line, in, err)) {
      fprintf(stderr, "gc7000: line %d: %s\n", ln, err.c_str());
      bad++;
      continue;
    }
    uint32_t d[4];
    to_dwords(encode(in), d);
    printf("0x%08x, 0x%08x, 0x%08x, 0x%08x,\n", d[0], d[1], d[2], d[3]);
  }
  return bad ? 1 : 0;
}

using Table = std::vector<std::pair<std::string, std::vector<uint32_t>>>;

static Table read_tables(const char *path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) {
    fprintf(stderr, "gc7000: cannot read %s\n", path);
    exit(2);
  }
  std::stringstream ss;
  ss << f.rdbuf();
  std::string t = ss.str();
  Table out;
  for (size_t p = 0; (p = t.find("static CODE_", p)) != std::string::npos;) {
    size_t name_end = t.find(':', p);
    std::string name = t.substr(p + 7, name_end - p - 7);
    size_t open = t.find("= [", name_end), close = t.find("];", open);
    std::vector<uint32_t> words;
    for (size_t q = open; (q = t.find("0x", q)) != std::string::npos && q < close; q += 2)
      words.push_back((uint32_t)strtoul(t.c_str() + q, nullptr, 16));
    out.push_back({name, words});
    p = close;
  }
  return out;
}

static int cmd_corpus(int argc, char **argv) {
  bool verbose = false, flips = false;
  long flipped = 0, flip_undecoded = 0, flip_bad = 0;
  int shaders = 0, insts = 0, nomatch = 0, ambiguous = 0, reencode = 0, reasm = 0, braces = 0, misaligned = 0;
  std::map<std::string, int> hist;
  for (int a = 0; a < argc; a++) {
    if (!strcmp(argv[a], "-v") || !strcmp(argv[a], "--flips")) {
      (argv[a][1] == 'v' ? verbose : flips) = true;
      continue;
    }
    const char *base = strrchr(argv[a], '/') ? strrchr(argv[a], '/') + 1 : argv[a];
    for (auto &[name, words] : read_tables(argv[a])) {
      shaders++;
      if (words.size() % 4) {
        misaligned++;
        printf("MISALIGNED %s:%s %zu dwords\n", base, name.c_str(), words.size());
        continue;
      }
      if (verbose) printf("%s:%s\n", base, name.c_str());
      for (size_t i = 0; i < words.size(); i += 4) {
        insts++;
        const uint32_t *d = &words[i];
        Word w = from_dwords(d);
        Inst in;
        int r = decode(w, in);
        if (r) {
          (r == -1 ? nomatch : ambiguous)++;
          printf("%s %s:%s[%zu] %s\n", r == -1 ? "NO MATCH" : "AMBIGUOUS", base, name.c_str(), i / 4, hex4(d).c_str());
          continue;
        }
        hist[op(in.op).name]++;
        if (encode(in) != w) {
          reencode++;
          printf("ENCODE DIFFERS %s:%s[%zu] %s\n", base, name.c_str(), i / 4, hex4(d).c_str());
        }
        std::string text = disasm(in), err;
        if (text.find('{') != std::string::npos) braces++;
        if (verbose) printf("  %3zu  %s\n", i / 4, text.c_str());
        Inst back;
        bool ok = assemble(text, back, err);
        if (!ok || encode(back) != w) {
          reasm++;
          uint32_t e[4] = {};
          if (ok) to_dwords(encode(back), e);
          printf("TEXT DIFFERS %s:%s[%zu] %s  %s  -> %s\n", base, name.c_str(), i / 4, hex4(d).c_str(), text.c_str(),
                 ok ? hex4(e).c_str() : err.c_str());
        }
        for (unsigned b = 0; flips && b < 128; b++) {
          Word f = w;
          (b < 64 ? f.lo : f.hi) ^= 1ull << (b & 63);
          Inst fi, fb;
          flipped++;
          if (decode(f, fi)) {
            flip_undecoded++;
            continue;
          }
          std::string ft = disasm(fi), ferr;
          if (ft == text || !assemble(ft, fb, ferr) || encode(fb) != f) {
            if (flip_bad++ < 20)
              printf("FLIP %s:%s[%zu] bit %u: %s  ->  %s  %s\n", base, name.c_str(), i / 4, b, text.c_str(), ft.c_str(),
                     ferr.c_str());
          }
        }
      }
    }
  }
  printf("shaders      %d\n", shaders);
  printf("instructions %d\n", insts);
  printf("  decoded to exactly one instruction: %d\n", insts - nomatch - ambiguous);
  printf("  no match  (table cannot read):      %d\n", nomatch);
  printf("  ambiguous (table cannot choose):    %d\n", ambiguous);
  printf("  encode(decode(w)) != w:             %d\n", reencode);
  printf("  assemble(disasm(w)) != w:           %d\n", reasm);
  printf("  text with raw fields in braces:     %d\n", braces);
  if (flips)
    printf("  bit flips: %ld; no single instruction: %ld; a new text that assembles back: %ld; not: %ld\n", flipped,
           flip_undecoded, flipped - flip_undecoded - flip_bad, flip_bad);
  if (misaligned) printf("  not a whole number of instructions: %d\n", misaligned);
  std::vector<std::pair<int, std::string>> h;
  for (auto &[k, v] : hist) h.push_back({-v, k});
  std::sort(h.begin(), h.end());
  printf("  distinct opcodes seen: %zu of %d in the table\n", h.size(), num_ops());
  for (auto &[n, k] : h) printf("      %-22s %d\n", k.c_str(), -n);
  return nomatch || ambiguous || reencode || reasm || misaligned || flip_bad ? 1 : 0;
}

int main(int argc, char **argv) {
  if (argc < 2) return usage();
  if (!strcmp(argv[1], "dis")) return cmd_dis(argc - 2, argv + 2);
  if (!strcmp(argv[1], "asm")) {
    if (argc == 2 || !strcmp(argv[2], "-")) return cmd_asm(std::cin);
    std::ifstream f(argv[2]);
    if (!f) return fprintf(stderr, "gc7000: cannot read %s\n", argv[2]), 2;
    return cmd_asm(f);
  }
  if (!strcmp(argv[1], "corpus")) return cmd_corpus(argc - 2, argv + 2);
  if (!strcmp(argv[1], "check")) return cmd_check(argc - 2, argv + 2);
  if (!strcmp(argv[1], "rewrite") && argc == 4) {
    std::ifstream f(argv[3]);
    if (!f) return fprintf(stderr, "gc7000: cannot read %s\n", argv[3]), 2;
    std::stringstream ss;
    ss << f.rdbuf();
    std::string out, err;
    if (!to_es310(ss.str(), !strcmp(argv[2], "frag"), out, err)) return fprintf(stderr, "gc7000: %s\n", err.c_str()), 1;
    fputs(out.c_str(), stdout);
    return 0;
  }
  if (!strcmp(argv[1], "etna-shc")) return cmd_etna_shc(argc - 2, argv + 2);
  if (!strcmp(argv[1], "compile") && argc == 4) {
    std::ifstream f(argv[3]);
    if (!f) return fprintf(stderr, "gc7000: cannot read %s\n", argv[3]), 2;
    std::stringstream ss;
    ss << f.rdbuf();
    bool frag = !strcmp(argv[2], "frag");
    std::vector<uint32_t> words;
    spv::Module m;
    std::string err;
    if (!glsl_to_spirv(ss.str(), frag, words, err) || !spv::read(words, m, err))
      return fprintf(stderr, "gc7000: %s\n", err.c_str()), 1;
    Compiled c;
    if (!compile(m, frag, c, err)) return fprintf(stderr, "gc7000: not compiled: %s\n", err.c_str()), 1;
    c.name = argv[3];
    fputs(write(c).c_str(), stdout);
    for (size_t i = 0; i + 3 < c.code.size(); i += 4) {
      Inst in;
      if (!decode(from_dwords(&c.code[i]), in)) printf("    %s\n", disasm(in).c_str());
    }
    return 0;
  }
  return usage();
}
