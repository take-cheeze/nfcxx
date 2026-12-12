/* mrbrt_gem_string_ext.c: builtins of mruby-string-ext (squeeze, codepoints, each_char without a block, tr and tr_s and
 * their bang forms), a part of the runtime (mrbrt_internal.h). mrbrt.c #includes it; with -DMRBBC_SEPARATE_GEMS=1 it is an
 * object of its own, which a build without the gem leaves out. The gem's other builtins share their dispatch with core
 * methods and stay in mrbrt.c. */
#include "mrbrt_internal.h"

/* String#squeeze(*sets) and squeeze!(*sets) (argv[0] is the receiver, argc counts it): a run of one character that is in
 * every set (any character without one) becomes one; the sets are count's (ASCII, ^ and ranges; a multi-byte character is
 * in a negated set only). squeeze! changes the receiver (FrozenError first, as CRuby's) and gives nil when nothing changed. */
void mrbbc_str_squeeze(MV *dst, const MV *argv, long argc, int bang) {
  const MV *recv = &argv[0];
  unsigned char in[256], table[256];
  const MStr *s;
  Buf b = BUF_INIT;
  long i, k, prev = -1, prev_span = 0;
  int changed = 0;
  if (tag_of(recv) != MRBBC_STR) no_method(bang ? "squeeze!" : "squeeze", recv);
  memset(in, 1, sizeof in);
  for (k = 1; k < argc; k++) {
    int c;
    if (tag_of(&argv[k]) != MRBBC_STR) {
      char msg[160];
      snprintf(msg, sizeof msg, "no implicit conversion of %s into String", type_text(&argv[k]));
      mrbbc_raise("TypeError", msg);
    }
    count_set(table, str_of(&argv[k]));
    for (c = 0; c < 256; c++) in[c] = in[c] && table[c];
  }
  if (bang) check_mutable(recv);
  s = str_of(recv);
  for (i = 0; i < s->len;) {
    long span = str_char_span(s, i);
    int member = span == 1 ? in[(unsigned char)s->p[i]] : in[0x80];
    if (member && prev >= 0 && prev_span == span && memcmp(s->p + prev, s->p + i, (size_t)span) == 0) {
      changed = 1;
    } else {
      buf_put(&b, s->p + i, (size_t)span);
    }
    prev = i;
    prev_span = span;
    i += span;
  }
  if (bang) {
    if (!changed) {
      buf_release(&b);
      mv_store_counted(dst, nil_value());
      return;
    }
    mrbbc_str_resize((MV *)recv, 0);
    mrbbc_str_append((MV *)recv, b.p ? b.p : "", (long)b.n);
    buf_release(&b);
    mv_store_counted(dst, *recv);
    return;
  }
  {
    MV out = new_str_enc(s->enc, b.p ? b.p : "", (long)b.n);
    buf_release(&b);
    mv_store_counted(dst, out);
  }
}

/* String#codepoints: the Integer of each character (a UTF-8 String's code points, CRuby's ArgumentError "invalid byte
 * sequence in UTF-8" for a broken one; the bytes of a BINARY or US-ASCII String) */
void mrbbc_str_codepoints(MV *dst, const MV *recv) {
  MV roots[2];
  MrbbcGCFrame frame;
  long i = 0;
  if (tag_of(recv) != MRBBC_STR) no_method("codepoints", recv);
  mrbbc_gc_enter(&frame, roots, 2);
  mv_store_counted(&roots[0], *recv);
  mv_store_counted(&roots[1], new_ary_value(0));
  while (i < str_of(&roots[0])->len) {
    const MStr *s = str_of(&roots[0]);
    MV cp;
    if (s->enc == MRBBC_ENC_UTF8) {
      long span = utf8_span(s->p + i, s->len - i);
      if (span <= 0) mrbbc_raise("ArgumentError", "invalid byte sequence in UTF-8");
      cp = int_value(utf8_decode((const unsigned char *)s->p, s->len, &i));
    } else {
      cp = int_value((unsigned char)s->p[i]);
      i++;
    }
    mrbbc_ary_push(&roots[1], &cp);
  }
  mv_store_counted(dst, roots[1]);
  mrbbc_gc_leave(&frame);
}

/* String#each_char without a block: the one-byte Strings of the receiver, in order (as mrbbc_iter's each_char yields them) */
void mrbbc_str_chars(MV *dst, const MV *recv) {
  MV roots[3];
  MrbbcGCFrame frame;
  long i;
  if (tag_of(recv) != MRBBC_STR) mrbbc_no_method(recv, "each_char");
  mrbbc_gc_enter(&frame, roots, 3);
  mv_store_counted(&roots[0], *recv);
  mv_store_counted(&roots[1], new_ary_value(0));
  for (i = 0; i < str_of(&roots[0])->len; i++) {
    mv_store_counted(&roots[2], new_str_enc(str_of(&roots[0])->enc, str_of(&roots[0])->p + i, 1));
    mrbbc_ary_push(&roots[1], &roots[2]);
  }
  mv_store_counted(dst, roots[1]);
  mrbbc_gc_leave(&frame);
}

/* tr's character list of a set: its bytes in order with the ranges (a-z) expanded and a backslash taking the next byte as
 * it is; *neg when it starts with ^ and has more (a negated set, from only). An ASCII set only. The list is out (cap bytes). */
static long tr_list(const MStr *set, unsigned char *out, long cap, int *neg, int from) {
  long i = 0, n = 0;
  *neg = 0;
  for (i = 0; i < set->len; i++)
    if ((unsigned char)set->p[i] >= 0x80) mrbbc_raise("NotImplementedError", "String#tr with a non-ASCII set is not lowered yet");
  i = 0;
  if (from && set->len > 1 && set->p[0] == '^') { *neg = 1; i = 1; }
  while (i < set->len) {
    unsigned char lo = (unsigned char)set->p[i], hi;
    int c;
    if (lo == '\\' && i + 1 < set->len) lo = (unsigned char)set->p[++i];
    hi = lo;
    if (i + 2 < set->len && set->p[i + 1] == '-') {
      hi = (unsigned char)set->p[i + 2];
      if (lo > hi) {
        char msg[96];
        snprintf(msg, sizeof msg, "invalid range \"%c-%c\" in string transliteration", lo, hi);
        mrbbc_raise("ArgumentError", msg);
      }
      i += 3;
    } else {
      i++;
    }
    for (c = lo; c <= hi; c++) {
      if (n == cap) mrbbc_raise("NotImplementedError", "String#tr with a set this long is not lowered yet");
      out[n++] = (unsigned char)c;
    }
  }
  return n;
}

/* tr (squeeze 0) and tr_s (squeeze 1) of the String recv from the set from to the list to (the last of to stands for the
 * positions past its end; an empty to deletes). A multi-byte character is in a negated set only. The bang forms change recv
 * and give nil when nothing changed. */
RT_SHARED void str_tr(MV *dst, const MV *recv, const MV *from, const MV *to, int squeeze, int bang) {
  enum { TR_KEEP = -1, TR_DELETE = -2 };
  unsigned char fl[4096], tl[4096];
  int map[256], neg, tneg, prev = -3;
  long nf, nt, i;
  const MStr *s;
  Buf b = BUF_INIT;
  char msg[160];
  int changed = 0, multi;
  const MV *bad = tag_of(from) != MRBBC_STR ? from : tag_of(to) != MRBBC_STR ? to : NULL;
  if (tag_of(recv) != MRBBC_STR) no_method(squeeze ? (bang ? "tr_s!" : "tr_s") : (bang ? "tr!" : "tr"), recv);
  if (bad) {
    snprintf(msg, sizeof msg, "no implicit conversion of %s into String", type_text(bad));
    mrbbc_raise("TypeError", msg);
  }
  nf = tr_list(str_of(from), fl, (long)sizeof fl, &neg, 1);
  nt = tr_list(str_of(to), tl, (long)sizeof tl, &tneg, 0);
  for (i = 0; i < 256; i++) map[i] = TR_KEEP;
  if (neg) {
    int in[256] = {0};
    for (i = 0; i < nf; i++) in[fl[i]] = 1;
    for (i = 0; i < 256; i++)
      if (!in[i]) map[i] = nt ? tl[nt - 1] : TR_DELETE;
  } else {
    for (i = 0; i < nf; i++)
      if (map[fl[i]] == TR_KEEP) map[fl[i]] = nt ? tl[i < nt ? i : nt - 1] : TR_DELETE;
  }
  /* a multi-byte character (UTF-8): what a byte outside the ASCII set maps to, which only a negated set changes */
  multi = neg ? (nt ? tl[nt - 1] : TR_DELETE) : TR_KEEP;
  s = str_of(recv);
  for (i = 0; i < s->len;) {
    long span = str_char_span(s, i);
    int m = span == 1 ? map[(unsigned char)s->p[i]] : multi;
    if (m == TR_KEEP) {
      buf_put(&b, s->p + i, (size_t)span);
      prev = -3;
    } else {
      changed = 1;
      if (m != TR_DELETE && !(squeeze && prev == m)) buf_char(&b, (char)m);
      prev = m == TR_DELETE ? prev : m;
    }
    i += span;
  }
  if (bang) {
    if (!changed) {
      buf_release(&b);
      mv_store_counted(dst, nil_value());
      return;
    }
    check_mutable(recv);
    mrbbc_str_resize((MV *)recv, 0);
    mrbbc_str_append((MV *)recv, b.p ? b.p : "", (long)b.n);
    buf_release(&b);
    mv_store_counted(dst, *recv);
    return;
  }
  {
    MV out = new_str_enc(s->enc, b.p ? b.p : "", (long)b.n);
    buf_release(&b);
    mv_store_counted(dst, out);
  }
}
