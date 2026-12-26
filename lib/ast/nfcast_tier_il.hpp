// nfcast tier, the IL route (docs/notes/ast.md, "The IL written by the tier"; TierOptions::Il): the typed lowered form of a unit
// written as Path B's IL (docs/il/il.txt), which pathb-jit compiles in this process. No C++ is written and no process starts.
//
// This file is a part of nfcast_tier.cpp, which includes it inside its namespaces, after Infer and Gen: it works on their types
// (Unit, ProtoIR, IExpr, IStmt, Inst) and it is the second writer of the same lowered form. What Gen writes as C++ over the
// functions of nfcast_tier_rt.h, IlGen writes as instructions, with those functions' bodies in place: tools/pathb-cg inlines
// nothing, so a helper that stayed a call would cost a call in every iteration. Each operation below names the function of
// nfcast_tier_rt.h (or of Gen) that it is the IL of; the two must change together. The rare half of a comparison of an integer with
// a float (an integer beyond 2^53) is the one thing that is a function of the unit (cmp_helper).
//
// The IL is not in SSA form: a variable of the lowered form is one temporary with as many definitions as it has assignments, and
// the values of a conditional come out of its branches the same way. tools/pathb-cg makes the SSA form (make_ssa).
//
// The interface of the code is Gen's: nfcast_tier_run(cx, args, result), the functions' depth counting, the context's fields, the
// words of the free variables and of the results. A number of either kind (an nfcr_N) is two temporaries here, its bits and its
// flag; it is passed as two arguments, and a function that returns one returns the bits and leaves the flag in nfcr_Ctx::rtag.
//
// Not written here, and left to the C++ routes (IlGen::refuse says which): nothing at present but a profile build, which never
// comes here (it is the gcc back end's).

struct IlGen {
  // A value: its type as the lowered form has it, and the operand that holds it.
  struct V {
    Ty t = Y_V;
    std::string r;       // the operand: a temporary or a constant; of an N, its bits as a long
    std::string f;       // of an N: its flag, a word (not 0: the bits are a float's)
    bool k = false;      // an integer constant, CI
    long long ci = 0;
  };

  Unit& U;
  Infer& in;
  std::string cur;     // the instructions of the function being written
  std::string allocs;  // its stack slots (the start block)
  std::string helpers; // the functions of the unit that are not instances (cmp_helper)
  std::vector<std::string> have_helpers;
  int ntmp = 0, nlab = 0, nslot = 0;
  int inst_idx = 0;
  bool dead = false;       // the block being written has ended: what follows is not reachable, and starts a block of its own
  bool bail_used = false;  // the function has the block an abandoned run goes through
  bool fv_used = false;    // the function reads the free variables' words
  bool jumps = false;      // a tail call of another instance was written as a jump: the calls go through the wrappers
  bool count = tier_counts();
  std::string refuse;      // why the unit is not written (the caller builds it from C++ then)
  std::vector<std::string> brk, cont;

  IlGen(Unit& u, Infer& i) : U(u), in(i) {}

  Inst& inst() { return in.insts[static_cast<std::size_t>(inst_idx)]; }
  ProtoIR& proto() { return *U.protos[static_cast<std::size_t>(inst().proto)]; }
  Ty ty(const IExpr* e) { return inst().ety[static_cast<std::size_t>(e->id)]; }
  bool is_osr() { return U.protos[0]->osr; }

  // ---- text ------------------------------------------------------------------------------------------------------------------------
  static std::string off(std::size_t n) { return num(static_cast<long long>(n)); }
  std::string T() { return "%t" + num(ntmp++); }
  std::string L() { return "@L" + num(nlab++); }
  void put(const std::string& s) {
    if (dead) {
      cur += L() + "\n";
      dead = false;
    }
    cur += "  ";
    cur += s;
    cur += '\n';
  }
  std::string def(char cls, const std::string& rhs) {
    std::string t = T();
    put(t + " =" + cls + " " + rhs);
    return t;
  }
  void set(const std::string& t, char cls, const std::string& rhs) { put(t + " =" + cls + " " + rhs); }
  void label(const std::string& l) {
    if (!dead) cur += "  jmp " + l + "\n";
    cur += l + "\n";
    dead = false;
  }
  void jmp(const std::string& l) {
    put("jmp " + l);
    dead = true;
  }
  void jnz(const std::string& c, const std::string& a, const std::string& b) {
    put("jnz " + c + ", " + a + ", " + b);
    dead = true;
  }
  // The block that abandons the run (nfct_bail).
  std::string bail() {
    bail_used = true;
    return "@bail";
  }
  // A float constant: its bits (the IL's constants are 64 bits, read as the instruction's class).
  static std::string dl(double d) {
    nfcr_i64 bits;
    std::memcpy(&bits, &d, sizeof bits);
    return num(bits);
  }
  static char cls(Ty t) { return t == Y_F ? 'd' : (t == Y_B || t == Y_Q) ? 'w' : 'l'; }
  static std::string vn(int v) { return "%v" + num(v); }
  // The address of a field of the context, and of a word of an array of words.
  std::string cx(std::size_t o) { return o ? def('l', "add %cx, " + off(o)) : std::string("%cx"); }
  std::string word(const std::string& base, long long k) { return k ? def('l', "add " + base + ", " + num(8 * k)) : base; }
  std::string fvw(long long k) {
    fv_used = true;
    return word("%fv", k);
  }
  std::string ext(const std::string& w) { return def('l', "extuw " + w); }
  std::string slot(std::size_t bytes) {
    std::string s = "%s" + num(nslot++);
    allocs += "  " + s + " =l alloc8 " + off(bytes) + "\n";
    return s;
  }

  // ---- numbers ---------------------------------------------------------------------------------------------------------------------
  V vi(const std::string& r) {
    V v;
    v.t = Y_I;
    v.r = r;
    return v;
  }
  V vf(const std::string& r) {
    V v;
    v.t = Y_F;
    v.r = r;
    return v;
  }
  V vb(const std::string& r) {
    V v;
    v.t = Y_B;
    v.r = r;
    return v;
  }
  V vk(long long c) {
    V v = vi(num(c));
    v.k = true;
    v.ci = c;
    return v;
  }

  // Runs ISINT or ISFLT for the kind V has: decided here for an integer or a float, by its flag for an N.
  template <class A, class B>
  void by_kind(const V& v, A isint, B isflt) {
    if (v.t == Y_I) return isint();
    if (v.t == Y_F) return isflt();
    std::string lf = L(), li = L(), lj = L();
    jnz(v.f, lf, li);
    label(li);
    isint();
    jmp(lj);
    label(lf);
    isflt();
    label(lj);
  }
  // V as a float where it is known to be one (an N: its bits).
  std::string fbits(const V& v) { return v.t == Y_F ? v.r : def('d', "cast " + v.r); }
  // nfcr_nd, Gen::D: V as a double.
  std::string D(const V& v) {
    if (v.t == Y_F) return v.r;
    if (v.t == Y_I) return v.k ? dl(static_cast<double>(v.ci)) : def('d', "sltof " + v.r);
    std::string t = T();
    by_kind(v, [&] { set(t, 'd', "sltof " + v.r); }, [&] { set(t, 'd', "cast " + v.r); });
    return t;
  }
  // nfcr_ni, nfcr_nf, Gen::conv: V as an N.
  V N(const V& v) {
    if (v.t == Y_N) return v;
    V n;
    n.t = Y_N;
    if (v.t == Y_F) {
      n.r = def('l', "cast " + v.r);
      n.f = "1";
    } else {
      n.r = v.r;
      n.f = "0";
    }
    return n;
  }
  V conv(const V& v, Ty to) { return to == Y_N ? N(v) : v; }

  // The result of an operation on numbers of either kind: T takes the bits and F the flag in each branch.
  V nres() {
    V r;
    r.t = Y_N;
    r.r = T();
    r.f = T();
    return r;
  }
  void nset_i(const V& r, const std::string& bits) {
    set(r.r, 'l', "copy " + bits);
    set(r.f, 'w', "copy 0");
  }
  void nset_f(const V& r, const std::string& d) {
    set(r.r, 'l', "cast " + d);
    set(r.f, 'w', "copy 1");
  }
  // Whether one of A and B is a float (`a.f | b.f`); at least one of them is an N.
  std::string either_flag(const V& a, const V& b) { return a.t == Y_I ? b.f : b.t == Y_I ? a.f : def('w', "or " + a.f + ", " + b.f); }

  // nfcr_idiv for a divisor that is not zero.
  std::string idiv_nz(const V& a, const V& b) {
    if (b.k && b.ci == 0) return "0";  // (not reached: zero_check has left)
    if (b.k && b.ci == -1) return def('l', "sub 0, " + a.r);
    std::string r = T(), lj;
    if (!b.k) {
      std::string lm = L(), lg = L();
      lj = L();
      jnz(def('w', "ceql " + b.r + ", -1"), lm, lg);
      label(lm);
      set(r, 'l', "sub 0, " + a.r);
      jmp(lj);
      label(lg);
    }
    // `if ((a ^ b) < 0 && a % b != 0) --q;` as the two jumps it is in C (they are rarely taken; without them the loop was slower)
    std::string l1 = L(), l2 = L(), l3 = L();
    set(r, 'l', "div " + a.r + ", " + b.r);
    jnz(b.k ? def('w', (b.ci > 0 ? "csltl " : "csgtl ") + a.r + ", 0") : def('w', "csltl " + def('l', "xor " + a.r + ", " + b.r) + ", 0"), l1, l3);
    label(l1);
    jnz(def('w', "cnel " + def('l', "rem " + a.r + ", " + b.r) + ", 0"), l2, l3);
    label(l2);
    set(r, 'l', "sub " + r + ", 1");
    label(l3);
    if (!b.k) label(lj);
    return r;
  }
  // nfcr_imod for a divisor that is not zero.
  std::string imod_nz(const V& a, const V& b) {
    if (b.k && (b.ci == -1 || b.ci == 0)) return "0";  // (0 is not reached: zero_check has left)
    std::string r = T(), lj;
    if (!b.k) {
      std::string lm = L(), lg = L();
      lj = L();
      jnz(def('w', "ceql " + b.r + ", -1"), lm, lg);
      label(lm);
      set(r, 'l', "copy 0");
      jmp(lj);
      label(lg);
    }
    // `if (r != 0 && (r ^ b) < 0) r += b;` as jumps, as in C; for a constant divisor the two tests are one
    std::string l1 = L(), l2 = L(), l3 = L();
    set(r, 'l', "rem " + a.r + ", " + b.r);
    if (b.k) {
      jnz(def('w', (b.ci > 0 ? "csltl " : "csgtl ") + r + ", 0"), l2, l3);
    } else {
      jnz(def('w', "cnel " + r + ", 0"), l1, l3);
      label(l1);
      jnz(def('w', "csltl " + def('l', "xor " + r + ", " + b.r) + ", 0"), l2, l3);
    }
    label(l2);
    set(r, 'l', "add " + r + ", " + b.r);
    label(l3);
    if (!b.k) label(lj);
    return r;
  }
  // nfct_idiv, nfct_imod: a divisor of zero abandons the run.
  void zero_check(const V& b) {
    if (b.k && b.ci != 0) return;
    if (b.k) return jmp(bail());
    std::string l = L();
    jnz(def('w', "ceql " + b.r + ", 0"), bail(), l);
    label(l);
  }

  // nfcr_shl (RIGHT: nfcr_shr, which is nfcr_shl of the negated count).
  std::string shift(const V& x, const V& y, bool right) {
    const char *fwd = right ? "shr " : "shl ", *back = right ? "shl " : "shr ";
    if (y.k) {
      if (y.ci <= -64 || y.ci >= 64) return "0";
      return y.ci >= 0 ? def('l', fwd + x.r + ", " + num(y.ci)) : def('l', back + x.r + ", " + num(-y.ci));
    }
    std::string r = T(), lin = L(), lz = L(), lp = L(), ln = L(), lj = L();
    jnz(def('w', "culel " + def('l', "add " + y.r + ", 63") + ", 126"), lin, lz);  // -63 <= y <= 63
    label(lz);
    set(r, 'l', "copy 0");
    jmp(lj);
    label(lin);
    jnz(def('w', "csltl " + y.r + ", 0"), ln, lp);
    label(lp);
    set(r, 'l', fwd + x.r + ", " + y.r);
    jmp(lj);
    label(ln);
    set(r, 'l', back + x.r + ", " + def('l', "sub 0, " + y.r));
    label(lj);
    return r;
  }
  // nfcr_sar
  std::string sar(const V& x, const V& y) {
    if (y.k) {
      if (y.ci < 0) return y.ci <= -64 ? std::string("0") : def('l', "shl " + x.r + ", " + num(-y.ci));
      return def('l', "sar " + x.r + ", " + num(y.ci >= 63 ? 63 : y.ci));
    }
    std::string r = T(), ln = L(), lp = L(), lz = L(), ls = L(), lb = L(), lc = L(), lj = L();
    jnz(def('w', "csltl " + y.r + ", 0"), ln, lp);
    label(ln);
    jnz(def('w', "cslel " + y.r + ", -64"), lz, ls);
    label(lz);
    set(r, 'l', "copy 0");
    jmp(lj);
    label(ls);
    set(r, 'l', "shl " + x.r + ", " + def('l', "sub 0, " + y.r));
    jmp(lj);
    label(lp);
    jnz(def('w', "csgel " + y.r + ", 63"), lb, lc);  // a count of 63 or more fills with the sign, as a count of 63 does
    label(lb);
    set(r, 'l', "sar " + x.r + ", 63");
    jmp(lj);
    label(lc);
    set(r, 'l', "sar " + x.r + ", " + y.r);
    label(lj);
    return r;
  }

  // Whether the float D is within the integers' range (the test of nfcr_f2i, nfcr_f2i_mode and nfcr_forlimit).
  std::string in_range(const std::string& d) {
    return def('w', "and " + def('w', "cged " + d + ", " + dl(-9223372036854775808.0)) + ", " + def('w', "cltd " + d + ", " + dl(9223372036854775808.0)));
  }
  // nfcr_f2i: the integer that the float D is exactly; any other float goes to FAIL.
  std::string f2i(const std::string& d, const std::string& fail) {
    std::string l1 = L(), l2 = L();
    jnz(in_range(d), l1, fail);
    label(l1);
    std::string i = def('l', "dtosi " + d);
    jnz(def('w', "ceqd " + def('d', "sltof " + i) + ", " + d), l2, fail);
    label(l2);
    return i;
  }
  // nfct_ntoi, Gen::toi: the integer a bitwise operator works on; a float without an integer value abandons the run.
  std::string toi(const V& v) {
    if (v.t != Y_N) return v.r;
    std::string r = T();
    by_kind(v, [&] { set(r, 'l', "copy " + v.r); }, [&] { set(r, 'l', "copy " + f2i(def('d', "cast " + v.r), bail())); });
    return r;
  }
  V vtoi(const V& v) { return v.t == Y_N ? vi(toi(v)) : v; }

  // nfcr_fmod
  std::string ffmod(const std::string& a, const std::string& b) {
    std::string m = T(), la = L(), lj = L();
    set(m, 'd', "call $fmod(d " + a + ", d " + b + ")");
    std::string x = def('w', "and " + def('w', "cgtd " + m + ", " + dl(0)) + ", " + def('w', "cltd " + b + ", " + dl(0)));
    std::string y = def('w', "and " + def('w', "cltd " + m + ", " + dl(0)) + ", " + def('w', "cgtd " + b + ", " + dl(0)));
    jnz(def('w', "or " + x + ", " + y), la, lj);
    label(la);
    set(m, 'd', "add " + m + ", " + b);
    label(lj);
    return m;
  }
  // nfcr_fidiv
  std::string ffidiv(const std::string& a, const std::string& b) { return def('d', "call $floor(d " + def('d', "div " + a + ", " + b) + ")"); }
  // nfcr_fpow; B_CONST: the exponent is the constant B_VAL
  std::string ffpow(const std::string& a, const std::string& b, bool b_const, double b_val) {
    if (b_const) return b_val == 2 ? def('d', "mul " + a + ", " + a) : def('d', "call $pow(d " + a + ", d " + b + ")");
    std::string r = T(), l2 = L(), lp = L(), lj = L();
    jnz(def('w', "ceqd " + b + ", " + dl(2)), l2, lp);
    label(l2);
    set(r, 'd', "mul " + a + ", " + a);
    jmp(lj);
    label(lp);
    set(r, 'd', "call $pow(d " + a + ", d " + b + ")");
    label(lj);
    return r;
  }

  // nfcr_lt_if, nfcr_le_if, nfcr_lt_fi, nfcr_le_fi as a function of the unit, with the integer first in every one: LE `<=`, INT_FIRST
  // the integer is the left operand. The integer that a double holds exactly is compared as a double in place (cmp_if); this is what
  // is left, written whole so that it stands by itself.
  std::string cmp_helper(bool le, bool int_first) {
    std::string name = std::string("$nfct_") + (le ? "le" : "lt") + (int_first ? "_if" : "_fi");
    if (std::find(have_helpers.begin(), have_helpers.end(), name) != have_helpers.end()) return name;
    have_helpers.push_back(name);
    bool ceil_mode = le != int_first;  // lt_if and le_fi round the float up
    std::string dcmp = std::string(le ? "cled " : "cltd ") + (int_first ? "%d, %f" : "%f, %d");
    std::string icmp = std::string(le ? "cslel " : "csltl ") + (int_first ? "%i, %k" : "%k, %i");
    std::string s = "function w " + name + "(l %i, d %f) {\n@start\n";
    s += "  %u =l add %i, 9007199254740992\n  %fits =w culel %u, 18014398509481984\n  jnz %fits, @fast, @slow\n";  // nfcr_fits_double
    s += "@fast\n  %d =d sltof %i\n  %r =w " + dcmp + "\n  ret %r\n";
    s += "@slow\n  %fl =d call $floor(d %f)\n";  // nfcr_f2i_mode
    if (ceil_mode) s += "  %ne =w cned %fl, %f\n  jnz %ne, @up, @rng\n@up\n  %fl =d add %fl, " + dl(1) + "\n";
    s += "@rng\n  %ge =w cged %fl, " + dl(-9223372036854775808.0) + "\n  %lt =w cltd %fl, " + dl(9223372036854775808.0) + "\n  %in =w and %ge, %lt\n  jnz %in, @in, @out\n";
    s += "@in\n  %k =l dtosi %fl\n  %r =w " + icmp + "\n  ret %r\n";
    s += std::string("@out\n  %r =w ") + (int_first ? "cgtd" : "cltd") + " %f, " + dl(0) + "\n  ret %r\n}\n";
    helpers += s;
    return name;
  }
  static bool fits_double(long long i) { return -(1LL << 53) <= i && i <= (1LL << 53); }
  // An integer against a float: nfcr_lt_if (INT_FIRST) or nfcr_lt_fi, with LE nfcr_le_if or nfcr_le_fi. I: the integer, F: the float.
  std::string cmp_if(bool le, bool int_first, const V& i, const std::string& f) {
    const char* cc = le ? "cled " : "cltd ";
    if (i.k && fits_double(i.ci)) {
      std::string d = dl(static_cast<double>(i.ci));
      return def('w', cc + (int_first ? d + ", " + f : f + ", " + d));
    }
    std::string r = T(), lf = L(), ls = L(), lj = L();
    jnz(def('w', "culel " + def('l', "add " + i.r + ", 9007199254740992") + ", 18014398509481984"), lf, ls);
    label(lf);
    std::string d = def('d', "sltof " + i.r);
    set(r, 'w', cc + (int_first ? d + ", " + f : f + ", " + d));
    jmp(lj);
    label(ls);
    set(r, 'w', "call " + cmp_helper(le, int_first) + "(l " + i.r + ", d " + f + ")");
    label(lj);
    return r;
  }
  // nfcr_eq_if: the integer I equals the float F.
  std::string eq_if(const V& i, const std::string& f) {
    std::string r = T(), lin = L(), lno = L(), lj = L();
    jnz(in_range(f), lin, lno);
    label(lin);
    std::string k = def('l', "dtosi " + f);
    set(r, 'w', "and " + def('w', "ceqd " + def('d', "sltof " + k) + ", " + f) + ", " + def('w', "ceql " + k + ", " + i.r));
    jmp(lj);
    label(lno);
    set(r, 'w', "copy 0");
    label(lj);
    return r;
  }
  // A < B (LE: A <= B) for numbers of any kinds: the plain comparisons, nfcr_lt_if and its kin, nfcr_nlt and nfcr_nle.
  std::string ncmp(bool le, const V& a, const V& b) {
    if (a.t == Y_I && b.t == Y_I) return def('w', (le ? "cslel " : "csltl ") + a.r + ", " + b.r);
    if (a.t == Y_F && b.t == Y_F) return def('w', (le ? "cled " : "cltd ") + a.r + ", " + b.r);
    if (a.t == Y_I && b.t == Y_F) return cmp_if(le, true, a, b.r);
    if (a.t == Y_F && b.t == Y_I) return cmp_if(le, false, b, a.r);
    std::string r = T();
    by_kind(
        a,
        [&] {
          by_kind(b, [&] { set(r, 'w', (le ? "cslel " : "csltl ") + a.r + ", " + b.r); }, [&] { set(r, 'w', "copy " + cmp_if(le, true, a, fbits(b))); });
        },
        [&] {
          std::string ad = fbits(a);
          by_kind(b, [&] { set(r, 'w', "copy " + cmp_if(le, false, b, ad)); }, [&] { set(r, 'w', (le ? "cled " : "cltd ") + ad + ", " + fbits(b)); });
        });
    return r;
  }
  // A == B for numbers of any kinds: nfcr_eq_if, nfcr_neq.
  std::string neq(const V& a, const V& b) {
    if (a.t == Y_I && b.t == Y_I) return def('w', "ceql " + a.r + ", " + b.r);
    if (a.t == Y_F && b.t == Y_F) return def('w', "ceqd " + a.r + ", " + b.r);
    if (a.t == Y_I && b.t == Y_F) return eq_if(a, b.r);
    if (a.t == Y_F && b.t == Y_I) return eq_if(b, a.r);
    std::string r = T();
    by_kind(
        a,
        [&] { by_kind(b, [&] { set(r, 'w', "ceql " + a.r + ", " + b.r); }, [&] { set(r, 'w', "copy " + eq_if(a, fbits(b))); }); },
        [&] {
          std::string ad = fbits(a);
          by_kind(b, [&] { set(r, 'w', "copy " + eq_if(b, ad)); }, [&] { set(r, 'w', "ceqd " + ad + ", " + fbits(b)); });
        });
    return r;
  }

  // Runs F(true) where a loop's step is above zero and F(false) where it is below: decided here when KNOWN (UP says which), else by
  // the word POS.
  template <class F>
  void by_sign(bool known, bool up, const std::string& pos, F f) {
    if (known) return f(up);
    std::string lp = L(), ln = L(), lj = L();
    jnz(pos, lp, ln);
    label(lp);
    f(true);
    jmp(lj);
    label(ln);
    f(false);
    label(lj);
  }

  // ---- the context -----------------------------------------------------------------------------------------------------------------
  // Counts one at SITE of the function being written, in a count run (Gen::tick).
  void tick(int site) {
    if (!count || site < 0) return;
    std::string a = fvw(2 * U.nfv + proto().sbase + site);
    put("storel " + def('l', "add " + def('l', "loadl " + a) + ", 1") + ", " + a);
  }
  // The flag of an N that a call has just returned (the callee left it in the context).
  std::string rtag_load() { return def('w', "copy " + def('l', "loadl " + cx(offsetof(nfcr_Ctx, rtag)))); }
  void depth_leave() {
    std::string a = cx(offsetof(nfcr_Ctx, depth));
    put("storel " + def('l', "sub " + def('l', "loadl " + a) + ", 1") + ", " + a);
  }
  // `return V` of a function whose result has the type RT: the flag of an N goes to the context.
  void ret_value(const V& v, Ty rt) {
    if (rt == Y_N) {
      V n = N(v);
      put("storel " + ext(n.f) + ", " + cx(offsetof(nfcr_Ctx, rtag)));
      put("ret " + n.r);
    } else {
      put("ret " + v.r);
    }
    dead = true;
  }
  void ret_zero(Ty rt) {
    if (rt == Y_V) put("ret");
    else put("ret 0");
    dead = true;
  }

  // ---- variables -------------------------------------------------------------------------------------------------------------------
  V get_var(int v) {
    V r;
    r.t = inst().vty[static_cast<std::size_t>(v)];
    r.r = def(cls(r.t), "copy " + vn(v));  // a copy: the variable may be assigned before the value is used
    if (r.t == Y_N) r.f = def('w', "copy " + vn(v) + "f");
    return r;
  }
  void set_var(int v, const V& x) {
    Ty t = inst().vty[static_cast<std::size_t>(v)];
    V c = conv(x, t);
    set(vn(v), cls(t), "copy " + c.r);
    if (t == Y_N) set(vn(v) + "f", 'w', "copy " + c.f);
  }
  // Gen::store: X into the variable VAR (a negative VAR is the upvalue -1 - VAR, whose words the engine copies back).
  void store(int var, const V& x) {
    if (var >= 0) return set_var(var, x);
    int g = proto().fvbase - 1 - var;
    Ty st = in.fvty[static_cast<std::size_t>(g)];
    if (st == Y_N) {
      V n = N(x);
      put("storel " + n.r + ", " + fvw(2 * g));
      put("storel " + ext(n.f) + ", " + fvw(2 * g + 1));
    } else if (st == Y_F) {
      put("stored " + x.r + ", " + fvw(2 * g));
    } else {
      put("storel " + (st == Y_B ? ext(x.r) : x.r) + ", " + fvw(2 * g));
    }
  }

  // ---- expressions -----------------------------------------------------------------------------------------------------------------
  // The operands in order (Gen::operands: here every value is in a temporary of its own, so the order of the instructions is the
  // order of evaluation).
  std::vector<V> operands(const std::vector<IExpr*>& kids) {
    std::vector<V> r;
    for (IExpr* k : kids) r.push_back(ex(k));
    return r;
  }

  // Gen::cond as jumps: to YES when E is true, to NO when it is not.
  void cond(IExpr* e, const std::string& yes, const std::string& no) {
    if (e->k == IExpr::And || e->k == IExpr::Or) {
      std::string mid = L();
      if (e->k == IExpr::And) cond(e->kids[0], mid, no);
      else cond(e->kids[0], yes, mid);
      label(mid);
      return cond(e->kids[1], yes, no);
    }
    if (e->k == IExpr::Unary && e->op == OPX_NOT) return cond(e->kids[0], no, yes);
    Ty t = ty(e);
    V v = ex(e);
    if (t == Y_B || t == Y_Q) jnz(v.r, yes, no);
    else jmp(yes);  // a number is true
  }
  // Gen::cond as a value: 1 or 0.
  std::string cond_val(IExpr* e) {
    if (e->k == IExpr::And || e->k == IExpr::Or) {
      std::string r = T(), ly = L(), ln = L(), lj = L();
      cond(e, ly, ln);
      label(ly);
      set(r, 'w', "copy 1");
      jmp(lj);
      label(ln);
      set(r, 'w', "copy 0");
      label(lj);
      return r;
    }
    if (e->k == IExpr::Unary && e->op == OPX_NOT) return def('w', "ceqw " + cond_val(e->kids[0]) + ", 0");
    Ty t = ty(e);
    V v = ex(e);
    return t == Y_B || t == Y_Q ? v.r : std::string("1");
  }

  // Gen::index_helper: the element of the array part of a table, a number of either kind; anything else abandons the run.
  V index(const V& t, const V& k) {
    const TableLayout& lay = table_layout();
    std::string i = def('l', "sub " + k.r + ", 1"), l1 = L(), l2 = L();
    jnz(def('w', "cugel " + i + ", " + def('l', "loaduw " + def('l', "add " + t.r + ", " + num(lay.asize)))), bail(), l1);
    label(l1);
    std::string e = def('l', "add " + def('l', "loadl " + def('l', "add " + t.r + ", " + num(lay.arr))) + ", " + def('l', "mul " + i + ", 16"));
    std::string tag = def('w', "loadub " + e);
    V n;
    n.t = Y_N;
    n.r = def('l', "loadl " + def('l', "add " + e + ", 8"));
    n.f = def('w', "ceqw " + tag + ", " + num(T_FLT));
    jnz(def('w', "or " + n.f + ", " + def('w', "ceqw " + tag + ", " + num(T_INT))), l2, bail());
    label(l2);
    return n;
  }

  // Gen::len_helper: `#t`, the border in the array part.
  V len(const V& t) {
    const TableLayout& lay = table_layout();
    std::string l1 = L(), l2 = L(), lloop = L(), lmid = L(), lnil = L(), lval = L(), ldone = L();
    jnz(def('w', "cnel " + def('l', "loadl " + def('l', "add " + t.r + ", " + num(lay.meta))) + ", 0"), bail(), l1);
    label(l1);
    std::string n = def('l', "loaduw " + def('l', "add " + t.r + ", " + num(lay.asize)));
    std::string before = def('l', "sub " + def('l', "loadl " + def('l', "add " + t.r + ", " + num(lay.arr))) + ", 16");  // element k is at BEFORE + 16 k
    auto tag = [&](const std::string& k) { return def('w', "loadub " + def('l', "add " + before + ", " + def('l', "mul " + k + ", 16"))); };
    std::string res = T(), lo = T(), hi = T();
    set(res, 'l', "copy " + n);
    set(lo, 'l', "copy 0");
    set(hi, 'l', "copy " + n);
    jnz(def('w', "ceql " + n + ", 0"), ldone, l2);
    label(l2);
    jnz(tag(n), ldone, lloop);
    label(lloop);  // LO is 0 or a key that has a value, HI one that has none
    set(res, 'l', "copy " + lo);
    std::string d = def('l', "sub " + hi + ", " + lo);
    jnz(def('w', "cugtl " + d + ", 1"), lmid, ldone);
    label(lmid);
    std::string m = def('l', "add " + lo + ", " + def('l', "shr " + d + ", 1"));
    jnz(tag(m), lval, lnil);
    label(lnil);
    set(hi, 'l', "copy " + m);
    jmp(lloop);
    label(lval);
    set(lo, 'l', "copy " + m);
    jmp(lloop);
    label(ldone);
    return vi(res);
  }

  // Gen::store_helper: the store of a number into a table. In place, after what the key had went into the undo log, when the table
  // has no metatable, the log has room and the key is in the array part, or one past its end with room there and nothing in the
  // hash part; else the engine's (nfcr_Ctx::tset).
  void store_elem(const V& t, const V& k, const V& v) {
    const TableLayout& lay = table_layout();
    std::string bits, tag;  // the payload as a long, and the tag
    if (v.t == Y_I) {
      bits = v.r;
      tag = num(T_INT);
    } else if (v.t == Y_F) {
      bits = def('l', "cast " + def('d', "copy " + v.r));
      tag = num(T_FLT);
    } else {
      bits = v.r;
      tag = def('l', "add " + def('l', "mul " + ext(def('w', "cnew " + v.f + ", 0")) + ", " + num(T_FLT - T_INT)) + ", " + num(T_INT));
    }
    std::string i = def('l', "sub " + k.r + ", 1"), l1 = L(), l2 = L(), lin = L(), lapp = L(), la1 = L(), la2 = L(), la3 = L(), lslow = L(), ldone = L();
    std::string lna = cx(offsetof(nfcr_Ctx, logn));
    jnz(def('w', "cnel " + def('l', "loadl " + def('l', "add " + t.r + ", " + num(lay.meta))) + ", 0"), lslow, l1);
    label(l1);
    std::string n = def('l', "loadl " + lna);
    jnz(def('w', "csltl " + n + ", " + def('l', "loadl " + cx(offsetof(nfcr_Ctx, logcap)))), l2, lslow);
    label(l2);
    std::string asa = def('l', "add " + t.r + ", " + num(lay.asize));
    std::string as = def('l', "loaduw " + asa);
    std::string e = def('l', "add " + def('l', "loadl " + def('l', "add " + t.r + ", " + num(lay.arr))) + ", " + def('l', "mul " + i + ", 16"));
    std::string e8 = def('l', "add " + e + ", 8");
    std::string l = def('l', "add " + def('l', "loadl " + cx(offsetof(nfcr_Ctx, log))) + ", " + def('l', "mul " + n + ", 32"));
    std::string n1 = def('l', "add " + n + ", 1");
    jnz(def('w', "cultl " + i + ", " + as), lin, lapp);
    label(lin);  // in the array part
    put("storel " + t.r + ", " + l);
    put("storel " + k.r + ", " + word(l, 1));
    put("storel " + def('l', "loadub " + e) + ", " + word(l, 2));
    put("storel " + def('l', "loadl " + e8) + ", " + word(l, 3));
    put("storel " + n1 + ", " + lna);
    put("storeb " + tag + ", " + e);
    put("storel " + bits + ", " + e8);
    jmp(ldone);
    label(lapp);  // one past its end, with room and an empty hash part
    jnz(def('w', "ceql " + i + ", " + as), la1, lslow);
    label(la1);
    jnz(def('w', "cultl " + as + ", " + def('l', "loaduw " + def('l', "add " + t.r + ", " + num(lay.acap)))), la2, lslow);
    label(la2);
    jnz(def('w', "loaduw " + def('l', "add " + t.r + ", " + num(lay.hused))), lslow, la3);
    label(la3);
    put("storel " + t.r + ", " + l);
    put("storel " + k.r + ", " + word(l, 1));
    put("storel " + num(kLogAppend) + ", " + word(l, 2));
    put("storel 0, " + word(l, 3));
    put("storel " + n1 + ", " + lna);
    put("storeb " + tag + ", " + e);
    put("storel " + bits + ", " + e8);
    put("storew " + def('l', "add " + as + ", 1") + ", " + asa);
    jmp(ldone);
    label(lslow);
    std::string fn = def('l', "loadl " + cx(offsetof(nfcr_Ctx, tset)));
    jnz(def('w', "call " + fn + "(l %cx, l " + t.r + ", l " + k.r + ", l " + bits + ", l " + tag + ")"), bail(), ldone);
    label(ldone);
  }

  // Gen::checkpoint: the live locals and the state of the loop (ST0, ST1: words after them; of the class CLS) into nfcr_Ctx::ck,
  // and the engine empties the undo log, once it holds nfcr_Ctx::logck stores.
  bool checkpoints() { return U.stores && inst_idx == 0 && is_osr(); }
  void checkpoint(const std::string& st0 = std::string(), const std::string& st1 = std::string(), char scls = 'l') {
    if (!checkpoints()) return;
    std::string lck = L(), lgo = L();
    jnz(def('w', "csgel " + def('l', "loadl " + cx(offsetof(nfcr_Ctx, logn))) + ", " + def('l', "loadl " + cx(offsetof(nfcr_Ctx, logck)))), lck, lgo);
    label(lck);
    ProtoIR& P = proto();
    std::string ck = def('l', "loadl " + cx(offsetof(nfcr_Ctx, ck)));
    for (int k = 0; k < P.nparams; ++k) put_word(ck, 2 * k, get_var(P.pvars[static_cast<std::size_t>(k)]));
    if (!st0.empty()) put(std::string("store") + scls + " " + st0 + ", " + word(ck, 2 * P.nparams));
    if (!st1.empty()) put(std::string("store") + scls + " " + st1 + ", " + word(ck, 2 * P.nparams + 1));
    put("call " + def('l', "loadl " + cx(offsetof(nfcr_Ctx, ckpt))) + "(l %cx)");
    label(lgo);
  }

  // `v < best ? v : best` of math.min (MN) and math.max, on values of the type RT: nfct_imin and the others of Gen::mh.
  V minmax(bool mn, Ty rt, const V& a, const V& b) {
    std::string c = mn ? ncmp(false, b, a) : ncmp(false, a, b), lb = L(), lj = L();
    V r;
    r.t = rt;
    r.r = T();
    set(r.r, cls(rt), "copy " + a.r);
    if (rt == Y_N) {
      r.f = T();
      set(r.f, 'w', "copy " + a.f);
    }
    jnz(c, lb, lj);
    label(lb);
    set(r.r, cls(rt), "copy " + b.r);
    if (rt == Y_N) set(r.f, 'w', "copy " + b.f);
    label(lj);
    return r;
  }

  // Gen::math: a math library function as an operation.
  V math(IExpr* e) {
    std::vector<V> o = operands(e->kids);
    Ty rt = ty(e);
    const V& a = o[0];
    auto call1 = [&](const char* fn) { return vf(def('d', std::string("call $") + fn + "(d " + D(a) + ")")); };
    switch (e->op) {
      case MO_SQRT: return call1("sqrt");
      case MO_ABS: {
        if (a.t == Y_F) return call1("fabs");
        if (a.t == Y_I) {  // nfcr_iabs
          std::string r = T(), ln = L(), lj = L();
          set(r, 'l', "copy " + a.r);
          jnz(def('w', "csltl " + a.r + ", 0"), ln, lj);
          label(ln);
          set(r, 'l', "sub 0, " + a.r);
          label(lj);
          return vi(r);
        }
        V r = nres();  // nfct_nabs
        by_kind(
            a,
            [&] {
              std::string ln = L(), lj = L();
              nset_i(r, a.r);
              jnz(def('w', "csltl " + a.r + ", 0"), ln, lj);
              label(ln);
              set(r.r, 'l', "sub 0, " + a.r);
              label(lj);
            },
            [&] { nset_f(r, def('d', "call $fabs(d " + def('d', "cast " + a.r) + ")")); });
        return r;
      }
      case MO_FLOOR:
      case MO_CEIL: {  // nfct_ffloor, nfct_fceil, nfct_nfloor, nfct_nceil
        const char* fn = e->op == MO_FLOOR ? "call $floor(d " : "call $ceil(d ";
        if (a.t == Y_I) return a;
        if (a.t == Y_F) return vi(f2i(def('d', fn + a.r + ")"), bail()));
        std::string r = T();
        by_kind(a, [&] { set(r, 'l', "copy " + a.r); }, [&] { set(r, 'l', "copy " + f2i(def('d', fn + def('d', "cast " + a.r) + ")"), bail())); });
        return vi(r);
      }
      case MO_TOINTEGER:  // nfct_ftoint, nfct_ntoi
        if (a.t == Y_I) return a;
        if (a.t == Y_F) return vi(f2i(a.r, bail()));
        return vi(toi(a));
      case MO_MIN:
      case MO_MAX: {
        V r = conv(o[0], rt);
        for (std::size_t i = 1; i < o.size(); ++i) r = minmax(e->op == MO_MIN, rt, r, conv(o[i], rt));
        return r;
      }
      case MO_FMOD: {
        if (rt != Y_I) return vf(def('d', "call $fmod(d " + D(a) + ", d " + D(o[1]) + ")"));
        const V& b = o[1];  // nfct_ifmod
        if (b.k && b.ci == 0) {
          jmp(bail());
          return vk(0);
        }
        if (b.k) return b.ci == -1 ? vk(0) : vi(def('l', "rem " + a.r + ", " + b.r));
        std::string r = T(), l1 = L(), lz = L(), lg = L(), lj = L();
        jnz(def('w', "culel " + def('l', "add " + b.r + ", 1") + ", 1"), l1, lg);  // 0 or -1
        label(l1);
        jnz(def('w', "ceql " + b.r + ", 0"), bail(), lz);
        label(lz);
        set(r, 'l', "copy 0");
        jmp(lj);
        label(lg);
        set(r, 'l', "rem " + a.r + ", " + b.r);
        label(lj);
        return vi(r);
      }
      case MO_ULT: return vb(def('w', "cultl " + a.r + ", " + o[1].r));
      case MO_ATAN: {
        std::string x = D(a), y = o.size() > 1 ? D(o[1]) : dl(1.0);
        return vf(def('d', "call $atan2(d " + x + ", d " + y + ")"));
      }
      case MO_SIN: return call1("sin");
      case MO_COS: return call1("cos");
      case MO_TAN: return call1("tan");
      case MO_ASIN: return call1("asin");
      case MO_ACOS: return call1("acos");
      case MO_EXP: return call1("exp");
      default: return call1("log");  // MO_LOG, one argument
    }
  }

  V arith(IExpr* e) {
    Ty rt = ty(e);
    std::vector<V> o = operands(e->kids);
    const V &a = o[0], &b = o[1];
    switch (e->op) {
      case AR_ADD:
      case AR_SUB:
      case AR_MUL: {
        const char* name = e->op == AR_ADD ? "add " : e->op == AR_SUB ? "sub " : "mul ";
        if (rt == Y_I) return vi(def('l', name + a.r + ", " + b.r));  // nfcr_add, nfcr_sub, nfcr_mul
        if (rt == Y_F) return vf(def('d', name + D(a) + ", " + D(b)));
        V r = nres();  // nfcr_nadd, nfcr_nsub, nfcr_nmul
        std::string lf = L(), li = L(), lj = L();
        jnz(either_flag(a, b), lf, li);
        label(li);
        nset_i(r, def('l', name + a.r + ", " + b.r));
        jmp(lj);
        label(lf);
        std::string x = D(a), y = D(b);
        nset_f(r, def('d', name + x + ", " + y));
        label(lj);
        return r;
      }
      case AR_MOD:
      case AR_IDIV: {
        bool mod = e->op == AR_MOD;
        if (rt == Y_F) {
          std::string x = D(a), y = D(b);
          return vf(mod ? ffmod(x, y) : ffidiv(x, y));
        }
        if (rt == Y_I) {  // nfct_idiv, nfct_imod
          zero_check(b);
          return vi(mod ? imod_nz(a, b) : idiv_nz(a, b));
        }
        V r = nres();  // nfct_nidiv, nfct_nmod
        std::string lf = L(), li = L(), lj = L();
        jnz(either_flag(a, b), lf, li);
        label(li);
        zero_check(b);
        nset_i(r, mod ? imod_nz(a, b) : idiv_nz(a, b));
        jmp(lj);
        label(lf);
        std::string x = D(a), y = D(b);
        nset_f(r, mod ? ffmod(x, y) : ffidiv(x, y));
        label(lj);
        return r;
      }
      case AR_DIV: {
        std::string x = D(a), y = D(b);
        return vf(def('d', "div " + x + ", " + y));
      }
      case AR_POW: {
        const IExpr* kb = e->kids[1];
        bool bc = kb->k == IExpr::Const;
        std::string x = D(a), y = D(b);
        return vf(ffpow(x, y, bc, bc ? (kb->cty == Y_F ? kb->cd : static_cast<double>(kb->ci)) : 0));
      }
      default: break;
    }
    V x = vtoi(a), y = vtoi(b);  // a bitwise operator
    switch (e->op) {
      case AR_BAND: return vi(def('l', "and " + x.r + ", " + y.r));
      case AR_BOR: return vi(def('l', "or " + x.r + ", " + y.r));
      case AR_BXOR: return vi(def('l', "xor " + x.r + ", " + y.r));
      case AR_SHL: return vi(shift(x, y, false));
      case AR_SAR: return vi(sar(x, y));
      default: return vi(shift(x, y, true));
    }
  }

  // A call of instance J with the values O (Gen's nfct_cN): an N is two arguments, and the flag of one that comes back is in the context.
  V call_inst(const char* fn, int j, const std::vector<V>& o) {
    const Inst& J = in.insts[static_cast<std::size_t>(j)];
    std::string c = std::string("call ") + fn + num(j) + "(l %cx";
    for (std::size_t k = 0; k < o.size(); ++k) {
      Ty want = k < J.sig.size() ? J.sig[k] : o[k].t;
      if (want == Y_N) {
        V n = N(o[k]);
        c += ", l " + n.r + ", w " + n.f;
      } else {
        c += std::string(", ") + cls(want) + " " + o[k].r;
      }
    }
    c += ")";
    V r;
    r.t = J.ret;
    if (J.ret == Y_V) {
      put(c);
    } else {
      r.r = def(cls(J.ret), c);
      if (J.ret == Y_N) r.f = rtag_load();
    }
    return r;
  }

  // Gen::native_helper, in place: the arguments as words, the call through the engine, and the result.
  V ncall(IExpr* e) {
    std::vector<V> o = operands(e->kids);
    std::size_t n = o.size();
    std::string w = slot(n ? 16 * n : 8), r = slot(16);
    for (std::size_t i = 0; i < n; ++i) {
      const V& a = o[i];
      std::string w0 = word(w, static_cast<long long>(2 * i)), w1 = word(w, static_cast<long long>(2 * i + 1));
      switch (a.t) {
        case Y_F:
          put("stored " + a.r + ", " + w0);
          put("storel 1, " + w1);
          break;
        case Y_B:
          put("storel " + ext(a.r) + ", " + w0);
          put("storel 2, " + w1);
          break;
        case Y_N:
          put("storel " + a.r + ", " + w0);
          put("storel " + ext(a.f) + ", " + w1);
          break;
        default:
          put("storel " + a.r + ", " + w0);
          put("storel 0, " + w1);
          break;
      }
    }
    std::string fn = def('l', "loadl " + cx(offsetof(nfcr_Ctx, ncall))), ok = L();
    jnz(def('w', "call " + fn + "(l %cx, l " + num(proto().nbase + e->dep) + ", l " + w + ", l " + r + ")"), bail(), ok);
    label(ok);
    V v;
    v.t = ty(e);
    switch (v.t) {
      case Y_I: v.r = def('l', "loadl " + r); break;
      case Y_F: v.r = def('d', "loadd " + r); break;
      case Y_B: v.r = def('w', "copy " + def('l', "loadl " + r)); break;
      case Y_N:
        v.r = def('l', "loadl " + r);
        v.f = def('w', "copy " + def('l', "loadl " + word(r, 1)));
        break;
      default: break;
    }
    return v;
  }

  V ex(IExpr* e) {
    switch (e->k) {
      case IExpr::Const:
        if (e->cty == Y_I) return vk(e->ci);
        if (e->cty == Y_F) return vf(dl(e->cd));
        return vb(e->ci ? "1" : "0");
      case IExpr::Var: return get_var(e->var);
      case IExpr::Free: {
        tick(e->site);
        int g = proto().fvbase + e->fv;
        V v;
        v.t = in.fvty[static_cast<std::size_t>(g)];
        if (v.t == Y_N) {  // nfct_fvn
          v.r = def('l', "loadl " + fvw(2 * g));
          v.f = def('w', "copy " + def('l', "loadl " + fvw(2 * g + 1)));
        } else if (v.t == Y_F) {
          v.r = def('d', "loadd " + fvw(2 * g));
        } else if (v.t == Y_B) {
          v.r = def('w', "copy " + def('l', "loadl " + fvw(2 * g)));
        } else {
          v.r = def('l', "loadl " + fvw(2 * g));
        }
        return v;
      }
      case IExpr::Arith: return arith(e);
      case IExpr::Math: return math(e);
      case IExpr::Index: {
        std::vector<V> o = operands(e->kids);
        return index(o[0], vtoi(o[1]));
      }
      case IExpr::Len: return len(ex(e->kids[0]));
      case IExpr::Coal: {
        if (ty(e->kids[0]) != Y_V) return ex(e->kids[0]);  // never nil: the right operand is not evaluated
        ex(e->kids[0]);  // a call that returns nothing: nil
        return ex(e->kids[1]);
      }
      case IExpr::Unary: {
        if (e->op == OPX_NOT) return vb(def('w', "ceqw " + cond_val(e->kids[0]) + ", 0"));
        V a = ex(e->kids[0]);
        if (e->op == AR_UNM) {
          if (a.t == Y_I) return vi(def('l', "sub 0, " + a.r));  // nfcr_neg
          if (a.t == Y_F) return vf(def('d', "neg " + a.r));
          V r = nres();  // nfcr_nneg
          by_kind(a, [&] { nset_i(r, def('l', "sub 0, " + a.r)); }, [&] { nset_f(r, def('d', "neg " + def('d', "cast " + a.r))); });
          return r;
        }
        return vi(def('l', "xor " + toi(a) + ", -1"));
      }
      case IExpr::Cmp: {
        std::vector<V> o = operands(e->kids);
        switch (e->op) {
          case CMP_LT: return vb(ncmp(false, o[0], o[1]));
          case CMP_LE: return vb(ncmp(true, o[0], o[1]));
          case CMP_GT: return vb(ncmp(false, o[1], o[0]));
          default: return vb(ncmp(true, o[1], o[0]));
        }
      }
      case IExpr::Eq: {
        std::vector<V> o = operands(e->kids);
        std::string r = is_num(o[0].t) ? neq(o[0], o[1]) : def('w', "ceqw " + o[0].r + ", " + o[1].r);
        return vb(e->neg ? def('w', "ceqw " + r + ", 0") : r);
      }
      case IExpr::And:
      case IExpr::Or: {
        Ty t = ty(e);
        if (t == Y_B || t == Y_Q) {
          V v = vb(cond_val(e));
          v.t = t;
          return v;
        }
        // The left operand is a number, which is always true: `a and b` is b, `a or b` is a (and b is never evaluated).
        V a = ex(e->kids[0]);
        if (e->k == IExpr::Or) return a;
        return ex(e->kids[1]);
      }
      case IExpr::Cond: {  // each value is evaluated only when it is chosen
        Ty t = ty(e);
        std::string ly = L(), ln = L(), lj = L();
        V r;
        r.t = t;
        r.r = T();
        if (t == Y_N) r.f = T();
        cond(e->kids[0], ly, ln);
        label(ly);
        V a = conv(ex(e->kids[1]), t);
        set(r.r, cls(t), "copy " + a.r);
        if (t == Y_N) set(r.f, 'w', "copy " + a.f);
        jmp(lj);
        label(ln);
        V b = conv(ex(e->kids[2]), t);
        set(r.r, cls(t), "copy " + b.r);
        if (t == Y_N) set(r.f, 'w', "copy " + b.f);
        label(lj);
        return r;
      }
      case IExpr::Call: {
        tick(e->site);
        std::vector<V> o = operands(e->kids);
        return call_inst("$nfct_c", inst().cinst[static_cast<std::size_t>(e->id)], o);
      }
      case IExpr::NCall: return ncall(e);
    }
    return vk(0);
  }

  // ---- statements ------------------------------------------------------------------------------------------------------------------
  void emit_block(const IStmt* s) {
    if (s->k == IStmt::Block) {
      for (const IStmt* b : s->blocks) stmt(b);
    } else {
      stmt(s);
    }
  }
  // Gen::loop_body: a `break` goes to END, a `continue` to NEXT (the end of the iteration).
  void loop_body(const IStmt* loop, const std::string& end, const std::string& next) {
    brk.push_back(end);
    cont.push_back(next);
    tick(loop->site);
    emit_block(loop->blocks[0]);
    brk.pop_back();
    cont.pop_back();
  }

  // The word K of the words at BASE takes X, with its flag in the next word when it is an N (the results of a loop that is taken
  // over, the arguments of a tail jump).
  void put_word(const std::string& base, long long k, const V& x) {
    if (x.t == Y_N) {
      put("storel " + x.r + ", " + word(base, k));
      put("storel " + ext(x.f) + ", " + word(base, k + 1));
    } else if (x.t == Y_F) {
      put("stored " + x.r + ", " + word(base, k));
    } else {
      put("storel " + (cls(x.t) == 'w' ? ext(x.r) : x.r) + ", " + word(base, k));
    }
  }

  // Gen::writeback: the values of the live locals go out through O.
  void writeback() {
    ProtoIR& P = proto();
    for (int k = 0; k < P.nparams; ++k) put_word("%o", 2 * k, get_var(P.pvars[static_cast<std::size_t>(k)]));
  }

  bool self_call(const IExpr* e) {
    return e->k == IExpr::Call && inst().cinst[static_cast<std::size_t>(e->id)] == inst_idx && e->kids.size() == static_cast<std::size_t>(proto().nparams);
  }
  bool jump_ok(const IExpr* e) {
    if (is_osr() || e->k != IExpr::Call) return false;
    int j = inst().cinst[static_cast<std::size_t>(e->id)];
    const Inst& J = in.insts[static_cast<std::size_t>(j)];
    return j != inst_idx && J.ret == inst().ret && J.ret != Y_V && e->kids.size() == J.sig.size();
  }

  // Gen::for_loop
  void for_loop(const IStmt* s) {
    Ty ts = ty(s->exprs[0]), tp = s->exprs.size() > 2 ? ty(s->exprs[2]) : Y_I;
    std::vector<V> o = operands(std::vector<IExpr*>(s->exprs.begin(), s->exprs.end()));
    int var = s->vars[0];
    std::string lbody = L(), lnext = L(), lend = L();
    if (ts == Y_I && tp == Y_I) {  // an integer loop
      V i0 = o[0], st = o.size() > 2 ? o[2] : vk(1);
      zero_check(st);
      if (st.k && st.ci == 0) return;  // (the run has been abandoned)
      std::string pos = st.k ? std::string() : def('w', "csgtl " + st.r + ", 0");
      bool sk = st.k, up0 = st.ci > 0;
      std::string lim = T();
      auto forlimit = [&](const std::string& fl) {  // nfcr_forlimit: the limit given as a float
        std::string r = T(), lin = L(), lout = L(), lp = L(), lnp = L(), lj = L();
        by_sign(sk, up0, pos, [&](bool up) { set(r, 'd', std::string(up ? "call $floor(d " : "call $ceil(d ") + fl + ")"); });
        jnz(in_range(r), lin, lout);
        label(lin);
        set(lim, 'l', "dtosi " + r);
        jmp(lj);
        label(lout);
        jnz(def('w', "cgtd " + fl + ", " + dl(0)), lp, lnp);
        label(lp);  // beyond the largest integer: a loop that counts down does not run
        by_sign(sk, up0, pos, [&](bool up) {
          if (up) set(lim, 'l', "copy 9223372036854775807");
          else jmp(lend);
        });
        jmp(lj);
        label(lnp);
        by_sign(sk, up0, pos, [&](bool up) {
          if (up) jmp(lend);
          else set(lim, 'l', "copy -9223372036854775808");
        });
        label(lj);
      };
      const V& l = o[1];
      if (l.t == Y_I) set(lim, 'l', "copy " + l.r);
      else if (l.t == Y_F) forlimit(l.r);
      else by_kind(l, [&] { set(lim, 'l', "copy " + l.r); }, [&] { forlimit(def('d', "cast " + l.r)); });
      std::string cnt = T(), ix = T();
      by_sign(sk, up0, pos, [&](bool up) {  // the start beyond the limit: no iteration; else nfcr_forcount
        std::string lgo = L();
        jnz(def('w', (up ? "csgtl " : "csltl ") + i0.r + ", " + lim), lend, lgo);
        label(lgo);
        if (up) {
          set(cnt, 'l', "sub " + lim + ", " + i0.r);
          if (!(st.k && st.ci == 1)) set(cnt, 'l', "udiv " + cnt + ", " + st.r);
        } else {
          set(cnt, 'l', "sub " + i0.r + ", " + lim);
          std::string d = st.k ? num(static_cast<long long>(static_cast<nfcr_u64>(-(st.ci + 1)) + 1u))
                               : def('l', "add " + def('l', "sub 0, " + def('l', "add " + st.r + ", 1")) + ", 1");
          set(cnt, 'l', "udiv " + cnt + ", " + d);
        }
      });
      set(ix, 'l', "copy " + i0.r);
      label(lbody);
      set_var(var, vi(ix));
      loop_body(s, lend, lnext);
      label(lnext);
      std::string z = def('w', "ceql " + cnt + ", 0"), linc = L();
      set(cnt, 'l', "sub " + cnt + ", 1");
      jnz(z, lend, linc);
      label(linc);
      set(ix, 'l', "add " + ix + ", " + st.r);
      jmp(lbody);
    } else {  // a float loop
      std::string ix = T(), lim = D(o[1]);
      set(ix, 'd', "copy " + D(o[0]));
      const IExpr* se = s->exprs.size() > 2 ? s->exprs[2] : nullptr;
      bool sk = !se || se->k == IExpr::Const;
      double sv = !se ? 1.0 : se->cty == Y_F ? se->cd : static_cast<double>(se->ci);
      std::string st = se ? D(o[2]) : dl(1.0), pos;
      if (sk) {
        if (sv == 0) jmp(bail());
      } else {
        std::string l = L();
        jnz(def('w', "ceqd " + st + ", " + dl(0)), bail(), l);
        label(l);
        pos = def('w', "cltd " + dl(0) + ", " + st);
      }
      // like Lua's forprep: only a start beyond the limit skips the loop, so a NaN bound runs the body once
      by_sign(sk, 0 < sv, pos, [&](bool up) { jnz(def('w', "cltd " + (up ? lim + ", " + ix : ix + ", " + lim)), lend, lbody); });
      label(lbody);
      set_var(var, vf(ix));
      loop_body(s, lend, lnext);
      label(lnext);
      set(ix, 'd', "add " + ix + ", " + st);
      by_sign(sk, 0 < sv, pos, [&](bool up) { jnz(def('w', "cled " + (up ? ix + ", " + lim : lim + ", " + ix)), lbody, lend); });
    }
    label(lend);
  }

  // Gen::osr_for: the loop of a unit for on-stack replacement, from the state the interpreter hands over.
  void osr_for(const IStmt* s) {
    int var = s->vars[0];
    std::string lbody = L(), lnext = L(), lend = L(), ox = T();
    if (s->osr == 2) {
      std::string oc = T();
      set(ox, 'l', "copy %e0");
      set(oc, 'l', "copy %e1");
      label(lbody);
      checkpoint(ox, oc);  // the iteration about to run, and how many follow it
      set_var(var, vi(ox));
      loop_body(s, lend, lnext);
      label(lnext);
      std::string z = def('w', "ceql " + oc + ", 0"), linc = L();
      set(oc, 'l', "sub " + oc + ", 1");
      jnz(z, lend, linc);
      label(linc);
      set(ox, 'l', "add " + ox + ", %e2");
      jmp(lbody);
    } else {
      std::string ltest = L(), lp = L(), ln = L();
      set(ox, 'd', "copy %e0");
      label(ltest);
      jnz(def('w', "cgtd %e2, " + dl(0)), lp, ln);
      label(lp);
      jnz(def('w', "cled " + ox + ", %e1"), lbody, lend);
      label(ln);
      jnz(def('w', "cled %e1, " + ox), lbody, lend);
      label(lbody);
      checkpoint(ox, std::string(), 'd');
      set_var(var, vf(ox));
      loop_body(s, lend, lnext);
      label(lnext);
      set(ox, 'd', "add " + ox + ", %e2");
      jmp(ltest);
    }
    label(lend);
  }

  void stmt(const IStmt* s) {
    switch (s->k) {
      case IStmt::Block: emit_block(s); break;
      case IStmt::Decl:
      case IStmt::Assign: {
        std::vector<V> o = operands(s->exprs);
        if (s->k == IStmt::Decl || s->vars.size() == 1) {
          for (std::size_t i = 0; i < s->vars.size(); ++i) store(s->vars[i], o[i]);
        } else {
          for (std::size_t i = s->vars.size(); i > 0; --i) store(s->vars[i - 1], o[i - 1]);  // right to left, as the interpreter stores
        }
        break;
      }
      case IStmt::If: {
        std::string lend = L();
        for (std::size_t k = 0; k < s->exprs.size(); ++k) {
          std::string ly = L(), ln = L();
          cond(s->exprs[k], ly, ln);
          label(ly);
          emit_block(s->blocks[k]);
          jmp(lend);
          label(ln);
        }
        if (s->has_else) emit_block(s->blocks.back());
        label(lend);
        break;
      }
      case IStmt::While: {
        std::string lh = L(), lb = L(), le = L();
        label(lh);
        if (s->osr) checkpoint();  // before the test, where the interpreter goes on
        cond(s->exprs[0], lb, le);
        label(lb);
        loop_body(s, le, lh);
        jmp(lh);
        label(le);
        break;
      }
      case IStmt::Repeat: {
        std::string lb = L(), lc = L(), le = L();
        label(lb);
        if (s->osr) checkpoint();
        loop_body(s, le, lc);
        label(lc);
        cond(s->exprs[0], le, lb);
        label(le);
        break;
      }
      case IStmt::For: s->osr ? osr_for(s) : for_loop(s); break;
      case IStmt::Return: {
        if (inst_idx == 0 && is_osr()) {  // the function the loop is in returns: the value goes out through O, after the live locals
          if (!s->exprs.empty()) put_word("%o", 2 * proto().nparams, conv(ex(s->exprs[0]), inst().ret));
          writeback();
          put("ret 2");
          dead = true;
          break;
        }
        if (s->tail && self_call(s->exprs[0])) {  // Gen::self_tail
          const IExpr* e = s->exprs[0];
          tick(e->site);
          std::vector<V> o = operands(e->kids);
          for (std::size_t k = 0; k < o.size(); ++k) set_var(proto().pvars[k], o[k]);
          jmp("@top");
          break;
        }
        if (s->tail && jump_ok(s->exprs[0])) {  // Gen::tail_jump
          const IExpr* e = s->exprs[0];
          int j = inst().cinst[static_cast<std::size_t>(e->id)];
          const Inst& J = in.insts[static_cast<std::size_t>(j)];
          tick(e->site);
          std::vector<V> o = operands(e->kids);
          std::string targ = cx(offsetof(nfcr_Ctx, targ));
          int at = 0;
          for (std::size_t k = 0; k < o.size(); ++k) {
            put_word(targ, at, conv(o[k], J.sig[k]));
            at += J.sig[k] == Y_N ? 2 : 1;
          }
          jumps = true;
          put("storel " + num(j + 1) + ", " + cx(offsetof(nfcr_Ctx, tgt)));
          depth_leave();
          ret_zero(inst().ret);
          break;
        }
        if (s->exprs.empty()) {
          depth_leave();
          ret_zero(Y_V);
        } else {
          V v = ex(s->exprs[0]);
          depth_leave();
          ret_value(v, inst().ret);
        }
        break;
      }
      case IStmt::Break: jmp(brk.back()); break;
      case IStmt::Continue: jmp(cont.back()); break;
      case IStmt::CallStat: ex(s->exprs[0]); break;
      case IStmt::Store: {
        std::vector<V> o = operands(s->exprs);
        store_elem(o[0], vtoi(o[1]), o[2]);
        break;
      }
    }
  }

  // ---- functions -------------------------------------------------------------------------------------------------------------------
  // The parameters of instance IDX after the context: an N is its bits and its flag.
  std::string params(int idx) {
    Inst& I = in.insts[static_cast<std::size_t>(idx)];
    ProtoIR& P = *U.protos[static_cast<std::size_t>(I.proto)];
    std::string h;
    for (int k = 0; k < P.nparams; ++k) {
      Ty t = I.sig[static_cast<std::size_t>(k)];
      h += std::string(", ") + cls(t) + " %p" + num(k);
      if (t == Y_N) h += ", w %p" + num(k) + "f";
    }
    return h;
  }
  V param(int idx, int k) {
    V v;
    v.t = in.insts[static_cast<std::size_t>(idx)].sig[static_cast<std::size_t>(k)];
    v.r = "%p" + num(k);
    if (v.t == Y_N) v.f = v.r + "f";
    return v;
  }
  static std::string ret_cls(Ty r) { return r == Y_V ? std::string() : std::string(1, cls(r)) + " "; }

  void begin(int idx) {
    inst_idx = idx;
    cur.clear();
    allocs.clear();
    ntmp = nlab = nslot = 0;
    dead = bail_used = fv_used = false;
    brk.clear();
    cont.clear();
  }
  // Every variable has a value from the start, as in Gen's functions: a parameter's, or zero.
  void declare(int idx, const std::vector<int>& pidx) {
    Inst& I = inst();
    ProtoIR& P = proto();
    for (int v = 0; v < P.nvars; ++v) {
      Ty t = I.vty[static_cast<std::size_t>(v)];
      int k = pidx[static_cast<std::size_t>(v)];
      if (k >= 0) {
        set_var(v, param(idx, k));
      } else {
        set(vn(v), cls(t), "copy 0");
        if (t == Y_N) set(vn(v) + "f", 'w', "copy 0");
      }
    }
  }
  // The function's text: its head, the slots, the pointer to the free variables' words when it reads them, the body, and the block
  // an abandoned run leaves through (nfct_bail).
  std::string finish(const std::string& head) {
    std::string s = head + " {\n@start\n" + allocs;
    if (fv_used) s += "  %fva =l add %cx, " + off(offsetof(nfcr_Ctx, fv)) + "\n  %fv =l loadl %fva\n";
    s += cur;
    if (!dead) s += "  hlt\n";  // (no path gets here: every function ends in a return)
    if (bail_used) s += "@bail\n  %jb =l loadl %cx\n  call $longjmp(l %jb, w 1)\n  hlt\n";
    return s + "}\n";
  }
  void depth_guard() {  // `if (cx->depth >= cx->maxd) nfct_bail(cx);`
    std::string l = L();
    jnz(def('w', "csgel " + def('l', "loadl " + cx(offsetof(nfcr_Ctx, depth))) + ", " + def('l', "loadl " + cx(offsetof(nfcr_Ctx, maxd)))), bail(), l);
    label(l);
  }

  // Gen::function_osr: the first function of a unit for on-stack replacement. 0: the loop ended; 2: the function it is in returned.
  std::string function_osr() {
    begin(0);
    Inst& I = inst();
    ProtoIR& P = proto();
    std::vector<int> pidx(static_cast<std::size_t>(P.nvars), -1);
    for (int k = 0; k < P.nparams; ++k) pidx[static_cast<std::size_t>(P.pvars[static_cast<std::size_t>(k)])] = k;
    declare(0, pidx);
    if (P.has_math) depth_guard();
    stmt(P.body);
    writeback();
    put("ret 0");
    dead = true;
    (void)I;
    std::string h = "function w $nfct_f0(l %cx" + params(0);
    if (U.osr_style == TierLoopState::FOR_INT) h += ", l %e0, l %e1, l %e2";
    else if (U.osr_style == TierLoopState::FOR_FLT) h += ", d %e0, d %e1, d %e2";
    return finish(h + ", l %o)");
  }

  // Gen::function. NAME: nfct_f, or nfct_c in a unit without tail jumps, whose instances are called directly.
  std::string function(int idx) {
    if (idx == 0 && is_osr()) return function_osr();
    begin(idx);
    Inst& I = inst();
    ProtoIR& P = proto();
    std::vector<int> pidx(static_cast<std::size_t>(P.nvars), -1);
    for (int k = 0; k < P.nparams; ++k) pidx[static_cast<std::size_t>(k)] = k;
    declare(idx, pidx);
    depth_guard();
    std::string d = cx(offsetof(nfcr_Ctx, depth));
    put("storel " + def('l', "add " + def('l', "loadl " + d) + ", 1") + ", " + d);
    // A math function is a native call in the interpreter, which reports a stack overflow at the depth limit: left to it.
    if (P.has_math) depth_guard();
    label("@top");  // after the depth is counted: a self tail call starts the body again without counting it
    tick(P.entry_site);
    emit_block(P.body);
    if (can_complete(P.body)) {
      depth_leave();
      ret_zero(Y_V);
    } else if (!dead) {
      ret_zero(I.ret);
    }
    return finish("function " + ret_cls(I.ret) + "$nfct_\x01" + num(idx) + "(l %cx" + params(idx) + ")");
  }

  // Gen::wrapper_def: instance IDX, and then the targets its tail jumps name, one after another.
  std::string wrapper(int idx) {
    begin(idx);
    Inst& I = inst();
    ProtoIR& P = proto();
    std::vector<V> o;
    for (int k = 0; k < P.nparams; ++k) o.push_back(param(idx, k));
    std::string head = "function " + ret_cls(I.ret) + "$nfct_c" + num(idx) + "(l %cx" + params(idx) + ")";
    if (I.ret == Y_V) {
      call_inst("$nfct_f", idx, o);
      ret_zero(Y_V);
      return finish(head);
    }
    std::string r = T(), lh = L(), lb = L(), le = L(), tgt = cx(offsetof(nfcr_Ctx, tgt));
    set(r, cls(I.ret), "copy " + call_inst("$nfct_f", idx, o).r);
    label(lh);
    std::string t = def('l', "loadl " + tgt);
    jnz(def('w', "cnel " + t + ", 0"), lb, le);
    label(lb);
    put("storel 0, " + tgt);
    set(r, cls(I.ret), "call $nfct_d" + num(static_cast<int>(I.ret)) + "(l %cx, l " + def('l', "sub " + t + ", 1") + ")");
    jmp(lh);
    label(le);
    put("ret " + r);  // (the flag of an N is in the context, where the last function left it)
    dead = true;
    return finish(head);
  }

  // Gen::dispatch_def: the instance numbered %n with the arguments in the context.
  std::string dispatch(Ty r) {
    begin(0);
    std::string targ = cx(offsetof(nfcr_Ctx, targ));
    for (std::size_t i = 0; i < in.insts.size(); ++i) {
      if (!in.live[i] || in.insts[i].ret != r) continue;
      inst_idx = static_cast<int>(i);
      std::string ly = L(), ln = L();
      jnz(def('w', "ceql %n, " + num(static_cast<long long>(i))), ly, ln);
      label(ly);
      std::vector<V> o;
      int at = 0;
      for (Ty k : in.insts[i].sig) {
        V v;
        v.t = k;
        if (k == Y_N) {
          v.r = def('l', "loadl " + word(targ, at));
          v.f = def('w', "copy " + def('l', "loadl " + word(targ, at + 1)));
          at += 2;
        } else {
          v.r = k == Y_F ? def('d', "loadd " + word(targ, at)) : k == Y_B ? def('w', "copy " + def('l', "loadl " + word(targ, at))) : def('l', "loadl " + word(targ, at));
          at += 1;
        }
        o.push_back(v);
      }
      put("ret " + call_inst("$nfct_f", static_cast<int>(i), o).r);  // (an N: its flag stays where the instance left it)
      dead = true;
      label(ln);
    }
    jmp(bail());
    return finish("function " + ret_cls(r) + "$nfct_d" + num(static_cast<int>(r)) + "(l %cx, l %n)");
  }

  // Gen::trampoline and trampoline_osr: the entry point. The jmp_buf is a slot of its frame; a run that is abandoned comes back
  // through setjmp and returns 1.
  std::string trampoline() {
    begin(0);
    Inst& I = in.insts[0];
    ProtoIR& P = *U.protos[static_cast<std::size_t>(I.proto)];
    allocs += "  %jb =l alloc16 " + off(sizeof(jmp_buf)) + "\n";
    put("storel %jb, %cx");
    std::string lgo = L(), lab = L();
#if defined(__GLIBC__)
    const char* sj = "$_setjmp";  // what <setjmp.h>'s setjmp is
#else
    const char* sj = "$setjmp";
#endif
    jnz(def('w', std::string("call ") + sj + "(l %jb)"), lab, lgo);
    label(lab);
    put("ret 1");
    dead = true;
    label(lgo);
    std::vector<V> o;
    int n = P.nparams;
    auto arg = [&](Ty t, int k) {
      V v;
      v.t = t;
      v.r = t == Y_F ? def('d', "loadd " + word("%a", k)) : t == Y_B ? def('w', "copy " + def('l', "loadl " + word("%a", k))) : def('l', "loadl " + word("%a", k));
      return v;
    };
    for (int k = 0; k < n; ++k) o.push_back(arg(I.sig[static_cast<std::size_t>(k)], k));
    if (is_osr()) {
      std::string c = "call $nfct_f0(l %cx";
      for (const V& v : o) c += std::string(", ") + cls(v.t) + " " + v.r;
      if (U.osr_style == TierLoopState::FOR_INT || U.osr_style == TierLoopState::FOR_FLT) {
        Ty t = U.osr_style == TierLoopState::FOR_INT ? Y_I : Y_F;
        for (int k = 0; k < 3; ++k) c += std::string(", ") + cls(t) + " " + arg(t, n + k).r;
      }
      put("ret " + def('w', c + ", l %r)"));
    } else {
      V v = call_inst("$nfct_c", 0, o);
      if (I.ret == Y_F) put("stored " + v.r + ", %r");
      else if (I.ret != Y_V) put("storel " + (cls(I.ret) == 'w' ? ext(v.r) : v.r) + ", %r");
      put("ret 0");
    }
    dead = true;
    return finish("export function w $nfcast_tier_run(l %cx, l %a, l %r)");
  }

  // The unit's IL; empty, with REFUSE set, when the unit is not one this writer takes.
  std::string source() {
    if (sizeof(void*) != 8 || sizeof(nfcr_W) != 8) refuse = "not a 64-bit host";
    if (!refuse.empty()) return std::string();
    std::vector<std::string> bodies;
    for (std::size_t i = 0; i < in.insts.size(); ++i)
      if (in.live[i]) bodies.push_back(function(static_cast<int>(i)));
    std::string out = "# generated by the nfcast tier (docs/notes/ast.md, \"The IL written by the tier\")\n";
    // the calls are made through nfct_cN: the wrappers of a unit with tail jumps, else the instances themselves
    for (std::string& b : bodies) {
      std::size_t at = b.find('\x01');
      if (at != std::string::npos) b.replace(at, 1, jumps ? "f" : "c");
      out += b;
    }
    if (jumps) {
      std::vector<Ty> rets;
      for (std::size_t i = 0; i < in.insts.size(); ++i) {
        if (!in.live[i]) continue;
        if (!(i == 0 && is_osr())) out += wrapper(static_cast<int>(i));
        Ty r = in.insts[i].ret;
        if (r != Y_V && std::find(rets.begin(), rets.end(), r) == rets.end()) rets.push_back(r);
      }
      for (Ty r : rets) out += dispatch(r);
    }
    out += trampoline();
    out += helpers;
    return refuse.empty() ? out : std::string();
  }
};
