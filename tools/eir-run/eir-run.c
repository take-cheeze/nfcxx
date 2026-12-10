/* eir-run: an interpreter of ELVM's EIR text (shinh/elvm, ELVM.md), the reference that tests/elvm/run.sh runs the
 * output of scripts/pathb-eir-emit.rb on when ELVM's own eli is not given (ELVM_ELI). Written from the format's
 * description, not from ELVM's sources:
 *   - six registers A B C D SP BP, words of WORD_BITS bits (24 by default, ELVM's usual size), unsigned, wrapping;
 *   - memory of 2^WORD_BITS words, zero except the .data image, laid out from address 0 in source order;
 *   - instructions are grouped into basic blocks that share a pc: a label starts a new pc, a jump ends one, and a
 *     jump to a value goes to the first instruction with that pc (so a label's value is its pc);
 *   - execution starts at the label `main`; getc reads 0 at end of input; putc writes the low 8 bits.
 * The symbol _edata is the first address after the data.
 *
 * Usage: eir-run [--steps N] [--word-bits B] FILE.eir < input
 * Exit status 0 when the program executes exit, 2 on a malformed file, 3 when it runs past its last instruction, 4
 * when --steps N instructions ran without exit (a hang guard for tests).
 */
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MOV, ADD, SUB, LOAD, STORE, PUTC, GETC, EXIT, JEQ, JNE, JLT, JGT, JLE, JGE, JMP, EQ, NE, LT, GT, LE, GE, DUMP };
static const char *op_names[] = {"mov", "add", "sub", "load", "store", "putc", "getc", "exit", "jeq", "jne", "jlt",
                                 "jgt", "jle", "jge", "jmp", "eq", "ne", "lt", "gt", "le", "ge", "dump"};
enum { R_A, R_B, R_C, R_D, R_SP, R_BP };

typedef struct { int kind; /* 0 none, 1 imm, 2 reg, 3 sym */ uint32_t v; char *sym; } Val;
typedef struct { int op; Val a[3]; int argc; int pc; int line; } Inst;
typedef struct { char *name; uint32_t v; } Sym;

static Inst *insts; static int ninsts, cap_insts;
static Sym *syms; static int nsyms, cap_syms;
static Val *data; static int ndata, cap_data;
static uint32_t mask = 0xffffff;
static int line_no = 1;

static void die(const char *m) { fprintf(stderr, "eir-run: line %d: %s\n", line_no, m); exit(2); }

static void add_sym(const char *name, uint32_t v) {
  for (int i = 0; i < nsyms; i++)
    if (!strcmp(syms[i].name, name)) die("duplicate label");
  if (nsyms == cap_syms) syms = realloc(syms, sizeof(Sym) * (cap_syms = cap_syms ? cap_syms * 2 : 256));
  syms[nsyms].name = strdup(name);
  syms[nsyms++].v = v;
}

static int lookup(const char *name, uint32_t *v) {
  for (int i = 0; i < nsyms; i++)
    if (!strcmp(syms[i].name, name)) { *v = syms[i].v; return 1; }
  return 0;
}

static char *src; static size_t pos, len;
static int peekc(void) { return pos < len ? (unsigned char)src[pos] : EOF; }
static int getc_(void) { int c = peekc(); if (c != EOF) { pos++; if (c == '\n') line_no++; } return c; }
static void skip_blank(void) { while (peekc() == ' ' || peekc() == '\t' || peekc() == '\r') pos++; }
static int ident_char(int c) { return c != EOF && (isalnum(c) || c == '_' || c == '.'); }

static void read_ident(char *buf) {
  int n = 0;
  while (ident_char(peekc())) { if (n >= 63) die("identifier too long"); buf[n++] = (char)getc_(); }
  buf[n] = 0;
}

static Val read_val(void) {
  Val v = {0, 0, NULL};
  char buf[64];
  skip_blank();
  int c = peekc();
  if (c == '-' || isdigit(c)) {
    int neg = 0; long long n = 0;
    if (c == '-') { neg = 1; getc_(); }
    if (!isdigit(peekc())) die("digit expected");
    while (isdigit(peekc())) n = n * 10 + (getc_() - '0');
    v.kind = 1; v.v = (uint32_t)((neg ? -n : n) & mask);
    return v;
  }
  read_ident(buf);
  if (!buf[0]) die("operand expected");
  static const char *regs[] = {"A", "B", "C", "D", "SP", "BP"};
  for (int i = 0; i < 6; i++)
    if (!strcmp(buf, regs[i])) { v.kind = 2; v.v = (uint32_t)i; return v; }
  v.kind = 3; v.sym = strdup(buf);
  return v;
}

static void push_data(Val v) {
  if (ndata == cap_data) data = realloc(data, sizeof(Val) * (cap_data = cap_data ? cap_data * 2 : 4096));
  data[ndata++] = v;
}

static void parse(void) {
  int in_text = 1, pc = 0, boundary = 1;
  char buf[64];
  /* the entry: a jump to main, pc 0 */
  for (;;) {
    skip_blank();
    int c = peekc();
    if (c == EOF) break;
    if (c == '\n') { getc_(); continue; }
    if (c == '#') { while (peekc() != '\n' && peekc() != EOF) getc_(); continue; }
    read_ident(buf);
    if (!buf[0]) die("unexpected character");
    skip_blank();
    if (peekc() == ':') {
      getc_();
      if (in_text) {
        if (!boundary) pc++;
        boundary = 1;
        add_sym(buf, (uint32_t)pc);
      } else {
        add_sym(buf, (uint32_t)ndata);
      }
      continue;
    }
    if (!strcmp(buf, ".text")) { in_text = 1; continue; }
    if (!strcmp(buf, ".data")) { in_text = 0; while (peekc() != '\n' && peekc() != EOF) getc_(); continue; }
    if (!strcmp(buf, ".long")) { if (in_text) die(".long in text"); push_data(read_val()); continue; }
    if (!strcmp(buf, ".string")) {
      if (in_text) die(".string in text");
      skip_blank();
      if (getc_() != '"') die("expected '\"'");
      for (;;) {
        int ch = getc_();
        if (ch == EOF) die("unterminated string");
        if (ch == '"') break;
        if (ch == '\\') {
          ch = getc_();
          if (ch == 'n') ch = '\n'; else if (ch == 't') ch = '\t'; else if (ch == 'r') ch = '\r';
          else if (ch == 'x') {
            char h[3] = {(char)getc_(), (char)getc_(), 0};
            ch = (int)strtol(h, NULL, 16);
          }
        }
        Val v = {1, (uint32_t)ch, NULL};
        push_data(v);
      }
      Val z = {1, 0, NULL};
      push_data(z);
      continue;
    }
    if (!strcmp(buf, ".file") || !strcmp(buf, ".loc")) { while (peekc() != '\n' && peekc() != EOF) getc_(); continue; }
    int op = -1;
    for (int i = 0; i <= DUMP; i++)
      if (!strcmp(buf, op_names[i])) op = i;
    if (op < 0) die("unknown op");
    if (!in_text) die("instruction in data");
    int argc = (op <= STORE || (op >= EQ && op <= GE)) ? 2 : (op == PUTC || op == GETC || op == JMP) ? 1
             : (op >= JEQ && op <= JGE) ? 3 : 0;
    if (ninsts == cap_insts) insts = realloc(insts, sizeof(Inst) * (cap_insts = cap_insts ? cap_insts * 2 : 4096));
    Inst *in = &insts[ninsts++];
    memset(in, 0, sizeof *in);
    in->op = op; in->argc = argc; in->line = line_no;
    for (int i = 0; i < argc; i++) {
      if (i) { skip_blank(); if (getc_() != ',') die("comma expected"); }
      in->a[i] = read_val();
    }
    in->pc = pc;
    boundary = 0;
    if (op >= JEQ && op <= JMP) { pc++; boundary = 1; }
  }
  add_sym("_edata", (uint32_t)ndata);
}

static uint32_t resolve(Val *v) {
  if (v->kind == 3) {
    uint32_t x;
    if (!lookup(v->sym, &x)) { fprintf(stderr, "eir-run: undefined symbol %s\n", v->sym); exit(2); }
    v->kind = 1; v->v = x & mask;
  }
  return v->v;
}

int main(int argc, char **argv) {
  long long max_steps = -1;
  int bits = 24;
  const char *file = NULL;
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "--steps") && i + 1 < argc) max_steps = atoll(argv[++i]);
    else if (!strcmp(argv[i], "--word-bits") && i + 1 < argc) bits = atoi(argv[++i]);
    else file = argv[i];
  }
  if (!file || bits < 16 || bits > 30) { fprintf(stderr, "usage: eir-run [--steps N] [--word-bits 16..30] FILE.eir\n"); return 2; }
  mask = (1u << bits) - 1;
  FILE *fp = fopen(file, "rb");
  if (!fp) { perror(file); return 2; }
  size_t cap = 1 << 16; src = malloc(cap);
  size_t n;
  while ((n = fread(src + len, 1, cap - len, fp)) > 0) { len += n; if (len == cap) src = realloc(src, cap *= 2); }
  fclose(fp);
  parse();
  uint32_t *mem = calloc((size_t)mask + 1, sizeof(uint32_t));
  if (!mem) { fprintf(stderr, "eir-run: out of memory\n"); return 2; }
  for (int i = 0; i < ndata; i++) mem[i] = resolve(&data[i]) & mask;
  for (int i = 0; i < ninsts; i++)
    for (int j = 0; j < insts[i].argc; j++) resolve(&insts[i].a[j]);
  int npc = ninsts ? insts[ninsts - 1].pc + 1 : 0;
  int *pc_start = malloc(sizeof(int) * (npc + 1));
  for (int i = 0; i <= npc; i++) pc_start[i] = ninsts;
  for (int i = ninsts - 1; i >= 0; i--) pc_start[insts[i].pc] = i;
  uint32_t main_pc;
  if (!lookup("main", &main_pc)) { fprintf(stderr, "eir-run: no main\n"); return 2; }
  uint32_t r[6] = {0};
  long long steps = 0;
  int ip = main_pc < (uint32_t)npc ? pc_start[main_pc] : ninsts;
#define VAL(x) ((x).kind == 2 ? r[(x).v] : (x).v)
  while (ip < ninsts) {
    if (max_steps >= 0 && steps++ >= max_steps) { fflush(stdout); fprintf(stderr, "eir-run: step limit\n"); return 4; }
    Inst *in = &insts[ip++];
    uint32_t target;
    switch (in->op) {
    case MOV: r[in->a[0].v] = VAL(in->a[1]); break;
    case ADD: r[in->a[0].v] = (r[in->a[0].v] + VAL(in->a[1])) & mask; break;
    case SUB: r[in->a[0].v] = (r[in->a[0].v] - VAL(in->a[1])) & mask; break;
    case LOAD: r[in->a[0].v] = mem[VAL(in->a[1])]; break;
    case STORE: mem[VAL(in->a[1])] = r[in->a[0].v]; break;
    case PUTC: putchar((int)(VAL(in->a[0]) & 255)); break;
    case GETC: { int c = getchar(); r[in->a[0].v] = c == EOF ? 0 : (uint32_t)c; break; }
    case EXIT: fflush(stdout); return 0;
    case DUMP: break;
    case EQ: r[in->a[0].v] = r[in->a[0].v] == VAL(in->a[1]); break;
    case NE: r[in->a[0].v] = r[in->a[0].v] != VAL(in->a[1]); break;
    case LT: r[in->a[0].v] = r[in->a[0].v] < VAL(in->a[1]); break;
    case GT: r[in->a[0].v] = r[in->a[0].v] > VAL(in->a[1]); break;
    case LE: r[in->a[0].v] = r[in->a[0].v] <= VAL(in->a[1]); break;
    case GE: r[in->a[0].v] = r[in->a[0].v] >= VAL(in->a[1]); break;
    default: {
      int take = 1;
      if (in->op != JMP) {
        uint32_t x = r[in->a[1].v], y = VAL(in->a[2]);
        switch (in->op) {
        case JEQ: take = x == y; break;
        case JNE: take = x != y; break;
        case JLT: take = x < y; break;
        case JGT: take = x > y; break;
        case JLE: take = x <= y; break;
        default: take = x >= y; break;
        }
      }
      if (take) {
        target = VAL(in->a[0]);
        if (target >= (uint32_t)npc) { fflush(stdout); fprintf(stderr, "eir-run: jump to pc %u, out of the program\n", target); return 3; }
        ip = pc_start[target];
      }
    }
    }
  }
  fflush(stdout);
  fprintf(stderr, "eir-run: ran past the last instruction\n");
  return 3;
}
