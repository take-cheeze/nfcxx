/* Lines `OP A B` in, the runtime's answer to each out. Numbers go through String.toInt? and Int.repr. A line `nat ...`
 * stands for the operation on Nat. With an argument N, the file is read N times and nothing is printed (for timing). */
#include "../runtime/leanrt.c"

void leanf_0(LO *ret, LO *args) { (void)ret; (void)args; }
void leanf_apply(lrt_word fn, LO *dst, LO *args) { (void)fn; (void)dst; (void)args; }

typedef void (*op_fn)(LO *, LO *);
#define NAT(name) static void n_##name(LO *d, LO *v) { leanrt_nat_##name(d, &v[0], &v[1]); }
NAT(add) NAT(sub) NAT(mul) NAT(div) NAT(mod) NAT(eq) NAT(lt)

static const struct { const char *name; op_fn f; } ops[] = {
  { "add", leanrt_int_add }, { "sub", leanrt_int_sub }, { "mul", leanrt_int_mul }, { "div", leanrt_int_ediv },
  { "mod", leanrt_int_emod }, { "lt", leanrt_int_lt }, { "le", leanrt_int_le }, { "eq", leanrt_int_eq },
  { "abs", leanrt_int_natabs }, { "tonat", leanrt_int_tonat }, { "neg", leanrt_int_neg }, { "pow", leanrt_int_pow },
  { "nadd", n_add }, { "nsub", n_sub }, { "nmul", n_mul }, { "ndiv", n_div }, { "nmod", n_mod }, { "neq", n_eq },
  { "nlt", n_lt }, { "npow", leanrt_nat_pow }, { "and", leanrt_nat_land }, { "or", leanrt_nat_lor },
  { "xor", leanrt_nat_xor }, { "shl", leanrt_nat_shl }, { "shr", leanrt_nat_shr }, { "gcd", leanrt_nat_gcd },
};

int main(int argc, char **argv) {
  static char line[1 << 16];
  int rounds = argc > 1 ? atoi(argv[1]) : 0;
  while (fgets(line, sizeof line, stdin)) {
    char *name = strtok(line, " \n"), *x = strtok(NULL, " \n"), *y = strtok(NULL, " \n");
    if (!y) return 2;
    LO v[2] = { 0, 0 };
    for (int i = 0; i < 2; i++) {
      const char *w = i ? y : x;
      LO s = new_str(w, (lrt_word)strlen(w), "", 0), got = 0;
      leanrt_string_toint(&got, &s);
      leanrt_dec(&s);
      if (!LEANRT_IS_HEAP(got)) { printf("%s is not read as a number\n", i ? y : x); return 1; }
      v[i] = ((Ctor *)(uintptr_t)got)->fields[0];
      leanrt_inc(&v[i]);
      leanrt_dec(&got);
    }
    size_t k = 0;
    while (k < sizeof ops / sizeof *ops && strcmp(ops[k].name, name) != 0) k++;
    if (k == sizeof ops / sizeof *ops) { printf("no operation %s\n", name); return 2; }
    LO r = 0;
    for (int n = 1; n < rounds; n++) {
      ops[k].f(&r, v);
      leanrt_dec(&r);
      r = 0;
    }
    ops[k].f(&r, v);
    if (rounds == 0) {
      LO s = 0;
      leanrt_int_tostring(&s, &r);
      printf("%s %.17g\n", str_chars(s), int_to_double(&r));
      leanrt_dec(&s);
    }
    leanrt_dec(&r);
    leanrt_dec(&v[0]);
    leanrt_dec(&v[1]);
  }
  return 0;
}
