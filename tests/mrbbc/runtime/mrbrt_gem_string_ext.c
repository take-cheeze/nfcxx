/* mrbrt_gem_string_ext.c: builtins of mruby-string-ext (squeeze, codepoints, each_char without a block, tr and tr_s and
 * their bang forms), a part of the runtime (mrbrt_internal.h). mrbrt.c #includes it; with -DMRBBC_SEPARATE_GEMS=1 it is an
 * object of its own, which a build without the gem leaves out. The gem's other builtins share their dispatch with core
 * methods and stay in mrbrt.c. */
#include "mrbrt_internal.h"

/* String#squeeze(*sets) and squeeze!(*sets) (argv[0] is the receiver, argc counts it): a run of one character that is in
 * every set (any character without one) becomes one; the sets are count's (^ and ranges). squeeze! changes the receiver (FrozenError first, as CRuby's) and gives nil when nothing changed. */
void mrbbc_str_squeeze(MV *dst, const MV *argv, long argc, int bang) {
  const MV *recv = &argv[0];
  StrSets sets;
  const MStr *s;
  Buf b = BUF_INIT;
  long i, prev = -1, prev_span = 0;
  int changed = 0;
  if (tag_of(recv) != MRBBC_STR) no_method(bang ? "squeeze!" : "squeeze", recv);
  str_sets(&sets, argv + 1, argc - 1);
  if (bang) check_mutable(recv);
  s = str_of(recv);
  for (i = 0; i < s->len;) {
    long span = str_char_span(s, i);
    int member = str_sets_have(&sets, s, i, span);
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
      mv_fstore(dst, nil_value());
      return;
    }
    mrbbc_str_resize((MV *)recv, 0);
    mrbbc_str_append((MV *)recv, b.p ? b.p : "", (long)b.n);
    buf_release(&b);
    mv_fstore(dst, *recv);
    return;
  }
  {
    MV out = new_str_enc(s->enc, b.p ? b.p : "", (long)b.n);
    buf_release(&b);
    mv_fstore(dst, out);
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
  mv_fstore(&roots[0], *recv);
  mv_fstore(&roots[1], new_ary_value(0));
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
  mv_fstore(dst, roots[1]);
  mrbbc_gc_leave(&frame);
}

/* String#each_char without a block: the one-byte Strings (str_by_char: the characters) of the receiver, in order (as mrbbc_iter's each_char yields them) */
void mrbbc_str_chars(MV *dst, const MV *recv) {
  MV roots[3];
  MrbbcGCFrame frame;
  long i, span;
  if (tag_of(recv) != MRBBC_STR) mrbbc_no_method(recv, "each_char");
  mrbbc_gc_enter(&frame, roots, 3);
  mv_fstore(&roots[0], *recv);
  mv_fstore(&roots[1], new_ary_value(0));
  for (i = 0; i < str_of(&roots[0])->len; i += span) {
    span = str_by_char(str_of(&roots[0])) ? str_char_span(str_of(&roots[0]), i) : 1;
    mv_fstore(&roots[2], new_str_enc(str_of(&roots[0])->enc, str_of(&roots[0])->p + i, span));
    mrbbc_ary_push(&roots[1], &roots[2]);
  }
  mv_fstore(dst, roots[1]);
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


/* tr and tr_s with a set that has a non-ASCII character (URI's `tr(".+-", "\u01C0\u01C1\u01C2")`): the receiver and the sets are
 * decoded as UTF-8 characters, the sets' ranges expanded in code points, and each character maps by position as the ASCII
 * form does. A byte that is no UTF-8 sequence stands for itself. */
static long tr_decode(const unsigned char *p, long len, long *at) {
  unsigned char c = p[*at];
  long n = c < 0x80 ? 1 : c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1, v, k;
  if (n == 1 || *at + n > len) { (*at)++; return c; }
  v = c & (0xFF >> (n + 1));
  for (k = 1; k < n; k++) {
    if ((p[*at + k] & 0xC0) != 0x80) { (*at)++; return c; }
    v = (v << 6) | (p[*at + k] & 0x3F);
  }
  *at += n;
  return v;
}

static void tr_encode(Buf *b, long cp) {
  char o[4];
  if (cp < 0x80) { buf_char(b, (char)cp); return; }
  if (cp < 0x800) { o[0] = (char)(0xC0 | (cp >> 6)); o[1] = (char)(0x80 | (cp & 0x3F)); buf_put(b, o, 2); return; }
  if (cp < 0x10000) {
    o[0] = (char)(0xE0 | (cp >> 12)); o[1] = (char)(0x80 | ((cp >> 6) & 0x3F)); o[2] = (char)(0x80 | (cp & 0x3F));
    buf_put(b, o, 3);
    return;
  }
  o[0] = (char)(0xF0 | (cp >> 18)); o[1] = (char)(0x80 | ((cp >> 12) & 0x3F)); o[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
  o[3] = (char)(0x80 | (cp & 0x3F));
  buf_put(b, o, 4);
}

/* the next character of a tr set and the one its range ends with (itself without a range); a backslash takes the next character */
static void tr_wide_range(const MStr *set, long *at, long *lo, long *hi) {
  if (set->p[*at] == '\\' && *at + 1 < set->len) ++*at;
  *lo = *hi = tr_decode((const unsigned char *)set->p, set->len, at);
  if (*at + 1 < set->len && set->p[*at] == '-') {
    ++*at;
    if (set->p[*at] == '\\' && *at + 1 < set->len) ++*at;
    *hi = tr_decode((const unsigned char *)set->p, set->len, at);
    if (*lo > *hi) {
      char msg[96];
      if (*lo < 0x80) snprintf(msg, sizeof msg, "invalid range \"%c-%c\" in string transliteration", (int)*lo, (int)*hi);
      else snprintf(msg, sizeof msg, "invalid range in string transliteration");
      mrbbc_raise("ArgumentError", msg);
    }
  }
}
/* the place of cp in the set from the byte offset at, or -1 */
static long tr_wide_find(const MStr *set, long at, long cp) {
  long n = 0, lo, hi;
  while (at < set->len) {
    tr_wide_range(set, &at, &lo, &hi);
    if (cp >= lo && cp <= hi) return n + cp - lo;
    n += hi - lo + 1;
  }
  return -1;
}
/* the character at place k of the list, the last one past its end (-2 of an empty list) */
static long tr_wide_at(const MStr *set, long k) {
  long at = 0, n = 0, lo, hi = -2;
  while (at < set->len) {
    tr_wide_range(set, &at, &lo, &hi);
    if (k >= n && k <= n + hi - lo) return lo + k - n;
    n += hi - lo + 1;
  }
  return hi;
}
static void tr_check_valid(const MStr *s) {
  long i, span;
  if (!str_by_char(s)) return;
  for (i = 0; i < s->len; i += span) {
    span = utf8_span(s->p + i, s->len - i);
    if (span < 1) mrbbc_raise("ArgumentError", "invalid byte sequence in UTF-8");
  }
}

static int tr_has_wide(const MStr *set) {
  long i;
  for (i = 0; i < set->len; i++)
    if ((unsigned char)set->p[i] >= 0x80) return 1;
  return 0;
}

static void str_tr_wide(MV *dst, const MV *recv, const MV *from, const MV *to, int squeeze, int bang) {
  const MStr *s = str_of(recv), *f = str_of(from), *t = str_of(to);
  const int neg = f->len > 1 && f->p[0] == '^';
  long i = 0, prev = -3;
  int changed = 0;
  Buf b = BUF_INIT;
  tr_wide_find(f, neg, -1); /* (the ranges' errors, before anything changes) */
  tr_wide_at(t, 0);
  while (i < s->len) {
    long start = i, cp = tr_decode((const unsigned char *)s->p, s->len, &i), hit = tr_wide_find(f, neg, cp), m;
    if (neg) m = hit < 0 ? tr_wide_at(t, LONG_MAX) : -1;
    else m = hit < 0 ? -1 : tr_wide_at(t, hit);
    if (m == -1) {
      buf_put(&b, s->p + start, (size_t)(i - start));
      prev = -3;
    } else {
      changed = 1;
      if (m != -2 && !(squeeze && prev == m)) tr_encode(&b, m);
      prev = m == -2 ? prev : m;
    }
  }
  if (bang) {
    if (!changed) {
      buf_release(&b);
      mv_fstore(dst, nil_value());
      return;
    }
    check_mutable(recv);
    mrbbc_str_resize((MV *)recv, 0);
    mrbbc_str_append((MV *)recv, b.p ? b.p : "", (long)b.n);
    buf_release(&b);
    mv_fstore(dst, *recv);
    return;
  }
  {
    MV out = new_str_enc(s->enc, b.p ? b.p : "", (long)b.n);
    buf_release(&b);
    mv_fstore(dst, out);
  }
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
  int changed = 0, multi;
  if (tag_of(recv) != MRBBC_STR) no_method(squeeze ? (bang ? "tr_s!" : "tr_s") : (bang ? "tr!" : "tr"), recv);
  from = conv_arg(from, MRBBC_STR);
  to = conv_arg(to, MRBBC_STR);
  tr_check_valid(str_of(recv));
  tr_check_valid(str_of(from));
  tr_check_valid(str_of(to));
  if (tr_has_wide(str_of(from)) || tr_has_wide(str_of(to))) {
    str_tr_wide(dst, recv, from, to, squeeze, bang);
    return;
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
      mv_fstore(dst, nil_value());
      return;
    }
    check_mutable(recv);
    mrbbc_str_resize((MV *)recv, 0);
    mrbbc_str_append((MV *)recv, b.p ? b.p : "", (long)b.n);
    buf_release(&b);
    mv_fstore(dst, *recv);
    return;
  }
  {
    MV out = new_str_enc(s->enc, b.p ? b.p : "", (long)b.n);
    buf_release(&b);
    mv_fstore(dst, out);
  }
}
