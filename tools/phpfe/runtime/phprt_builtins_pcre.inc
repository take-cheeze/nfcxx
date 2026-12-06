/* preg_*: PHP's regular expressions on PCRE2, the library PHP uses (ext/pcre/php_pcre.c's behavior: the delimiters
 * and modifiers, the match arrays, empty-match stepping, the replacement references). */
#define PCRE2_CODE_UNIT_WIDTH 8
#include <ctype.h>
#include <pcre2.h>

typedef struct Regex {
  pcre2_code *code;
  int utf;
  uint32_t ncap;      /* capture groups + 1 */
  PStr **names;       /* names[i]: group i's name or NULL */
} Regex;

static PArr *regex_cache;
static int preg_error; /* preg_last_error() */
static const char *preg_fn = "preg_match";

/* PATTERN compiled (cached), or NULL after php's warning. */
static Regex *regex_compile(PStr *pat);
static Regex *regex_get(PStr *pat) {
  Regex *r = regex_compile(pat);
  if (!r) preg_error = 1; /* PREG_INTERNAL_ERROR, as php */
  return r;
}
static Regex *regex_compile(PStr *pat) {
  if (!regex_cache) regex_cache = new_arr(64);
  int64_t e = arr_find_cstr(regex_cache, pat->s);
  if (e >= 0 && (int64_t)strlen(pat->s) == pat->len) return ptr_of(&regex_cache->vals[e]);
  const char *p = pat->s, *end = pat->s + pat->len;
  while (p < end && isspace((unsigned char)*p)) p++;
  if (p == end) {
    warnf("%s(): Empty regular expression", preg_fn);
    return NULL;
  }
  char d = *p;
  if (isalnum((unsigned char)d) || d == '\\' || d == 0) {
    warnf("%s(): Delimiter must not be alphanumeric, backslash, or NUL", preg_fn);
    return NULL;
  }
  const char *start = ++p;
  char ed = d == '(' ? ')' : d == '[' ? ']' : d == '{' ? '}' : d == '<' ? '>' : d;
  if (ed == d) {
    while (p < end) {
      if (*p == '\\' && p + 1 < end) p++;
      else if (*p == d) break;
      p++;
    }
    if (p >= end) {
      warnf("%s(): No ending delimiter '%c' found", preg_fn, d);
      return NULL;
    }
  } else {
    int depth = 1;
    while (p < end) {
      if (*p == '\\' && p + 1 < end) p++;
      else if (*p == ed && --depth <= 0) break;
      else if (*p == d) depth++;
      p++;
    }
    if (p >= end) {
      warnf("%s(): No ending matching delimiter '%c' found", preg_fn, ed);
      return NULL;
    }
  }
  size_t plen = (size_t)(p - start);
  uint32_t opts = 0;
  int utf = 0;
  for (p++; p < end; p++) {
    switch (*p) {
      case 'i': opts |= PCRE2_CASELESS; break;
      case 'm': opts |= PCRE2_MULTILINE; break;
      case 's': opts |= PCRE2_DOTALL; break;
      case 'x': opts |= PCRE2_EXTENDED; break;
      case 'n': opts |= PCRE2_NO_AUTO_CAPTURE; break;
      case 'A': opts |= PCRE2_ANCHORED; break;
      case 'D': opts |= PCRE2_DOLLAR_ENDONLY; break;
      case 'U': opts |= PCRE2_UNGREEDY; break;
      case 'u': opts |= PCRE2_UTF | PCRE2_UCP; utf = 1; break;
      case 'J': opts |= PCRE2_DUPNAMES; break;
      case 'S': case 'X': break;
      case ' ': case '\n': case '\r': break;
      case 'e': warnf("%s(): Unknown modifier 'e'", preg_fn); return NULL;
      default:
        if (*p == 0) warnf("%s(): NUL is not a valid modifier", preg_fn);
        else warnf("%s(): Unknown modifier '%c'", preg_fn, *p);
        return NULL;
    }
  }
  int err;
  PCRE2_SIZE off;
  pcre2_code *code = pcre2_compile((PCRE2_SPTR)start, plen, opts, &err, &off, NULL);
  if (!code) {
    PCRE2_UCHAR msg[256];
    pcre2_get_error_message(err, msg, sizeof msg);
    warnf("%s(): Compilation failed: %s at offset %zu", preg_fn, (char *)msg, (size_t)off);
    return NULL;
  }
  pcre2_jit_compile(code, PCRE2_JIT_COMPLETE);
  Regex *r = xalloc(sizeof *r);
  r->code = code;
  r->utf = utf;
  uint32_t cc;
  pcre2_pattern_info(code, PCRE2_INFO_CAPTURECOUNT, &cc);
  r->ncap = cc + 1;
  r->names = NULL;
  uint32_t nn, es;
  PCRE2_SPTR tab;
  pcre2_pattern_info(code, PCRE2_INFO_NAMECOUNT, &nn);
  if (nn) {
    pcre2_pattern_info(code, PCRE2_INFO_NAMEENTRYSIZE, &es);
    pcre2_pattern_info(code, PCRE2_INFO_NAMETABLE, &tab);
    r->names = xalloc(sizeof(PStr *) * r->ncap);
    memset(r->names, 0, sizeof(PStr *) * r->ncap);
    for (uint32_t i = 0; i < nn; i++) {
      const unsigned char *ent = tab + i * es;
      int n = (ent[0] << 8) | ent[1];
      if (!r->names[n]) r->names[n] = cstr((const char *)ent + 2);
    }
  }
  if ((int64_t)strlen(pat->s) == pat->len) set_ptr(arr_set_cstr(regex_cache, pat->s), r);
  return r;
}

enum { PREG_PATTERN_ORDER = 1, PREG_SET_ORDER = 2, PREG_OFFSET_CAPTURE = 256, PREG_UNMATCHED_AS_NULL = 512,
       PREG_SPLIT_NO_EMPTY = 1, PREG_SPLIT_DELIM_CAPTURE = 2, PREG_SPLIT_OFFSET_CAPTURE = 4 };

static pcre2_match_data *mdata;

/* One match of R in S from OFFSET: pcre2_match's count (>0, or an error/PCRE2_ERROR_NOMATCH). */
static int regex_exec(Regex *r, PStr *s, size_t offset, uint32_t opts) {
  if (!mdata) mdata = pcre2_match_data_create(64, NULL);
  if (pcre2_get_ovector_count(mdata) < r->ncap) {
    pcre2_match_data_free(mdata);
    mdata = pcre2_match_data_create(r->ncap + 8, NULL);
  }
  int rc = pcre2_match(r->code, (PCRE2_SPTR)s->s, (size_t)s->len, offset, opts, mdata, NULL);
  if (rc == 0) rc = (int)pcre2_get_ovector_count(mdata);
  if (rc < 0 && rc != PCRE2_ERROR_NOMATCH) {
    if (rc == PCRE2_ERROR_MATCHLIMIT) preg_error = 2;
    else if (rc == PCRE2_ERROR_DEPTHLIMIT) preg_error = 6;
    else if (rc <= PCRE2_ERROR_UTF8_ERR1 && rc >= PCRE2_ERROR_UTF8_ERR21) preg_error = 4;
    else if (rc == PCRE2_ERROR_BADUTFOFFSET) preg_error = 5;
    else preg_error = 1;
  }
  return rc;
}

static size_t unit_len(Regex *r, PStr *s, size_t at) {
  if (!r->utf) return 1;
  unsigned char c = (unsigned char)s->s[at];
  size_t n = c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
  return at + n <= (size_t)s->len ? n : 1;
}

/* The value of group I of the last match: a string, null, or [value, offset]. */
static void group_value(PV *dst, PStr *s, PCRE2_SIZE *ov, uint32_t i, int flags) {
  PV v = {0};
  int unset = ov[2 * i] == PCRE2_UNSET;
  if (unset) {
    if (flags & PREG_UNMATCHED_AS_NULL) set_null(&v);
    else set_pstr(&v, new_str("", 0));
  } else {
    set_pstr(&v, new_str(s->s + ov[2 * i], (int64_t)(ov[2 * i + 1] - ov[2 * i])));
  }
  if (flags & PREG_OFFSET_CAPTURE) {
    PArr *pair = new_arr(2);
    *arr_append(pair) = v;
    set_long(arr_append(pair), unset ? -1 : (int64_t)ov[2 * i]);
    set_parr(dst, pair);
  } else {
    *dst = v;
  }
}

/* php's populate_subpat_array: the groups 0..COUNT-1 (named ones under their name too), and with
 * PREG_UNMATCHED_AS_NULL the rest as null. */
static PArr *match_array(Regex *r, PStr *s, int count, int flags) {
  PCRE2_SIZE *ov = pcre2_get_ovector_pointer(mdata);
  PArr *a = new_arr(r->ncap * 2 + 1);
  uint32_t upto = (flags & PREG_UNMATCHED_AS_NULL) ? r->ncap : (uint32_t)count;
  for (uint32_t i = 0; i < upto; i++) {
    PV v = {0};
    if (i < (uint32_t)count) {
      group_value(&v, s, ov, i, flags);
    } else {
      PCRE2_SIZE unset[2] = {PCRE2_UNSET, PCRE2_UNSET};
      group_value(&v, s, unset, 0, flags);
    }
    if (r->names && r->names[i]) *arr_set_cstr(a, r->names[i]->s) = pv_copy(&v);
    PV k = {0};
    set_long(&k, i);
    *arr_lookup_w(a, &k) = v;
  }
  return a;
}

static void set_out(PV *arg, PV v) { phprt_assign(W(arg), &v); }

static PStr *subject_str(PV *v) { return to_str(deref(v)); }

/* preg_match / preg_match_all */
static void preg_match_impl(PV *r, PV *args, int nargs, int global) {
  preg_error = 0;
  Regex *re = regex_get(to_str(deref(&args[0])));
  if (!re) {
    set_bool(r, 0);
    return;
  }
  PStr *s = subject_str(&args[1]);
  int64_t flags = nargs > 3 ? get_long(deref(&args[3])) : 0;
  int64_t off = nargs > 4 ? get_long(deref(&args[4])) : 0;
  if (off < 0) off = s->len + off < 0 ? 0 : s->len + off;
  if (off > s->len) {
    preg_error = 1;
    if (nargs > 2) {
      PV e = {0};
      set_parr(&e, new_arr(1));
      set_out(&args[2], e);
    }
    set_bool(r, 0);
    return;
  }
  int order = (int)(flags & 0xff);
  if (global && order == 0) order = PREG_PATTERN_ORDER;
  if (global && order != PREG_PATTERN_ORDER && order != PREG_SET_ORDER)
    fatalf("ValueError", "preg_match_all(): Argument #4 ($flags) must be a PREG_* constant");
  int sub_flags = (int)(flags & (PREG_OFFSET_CAPTURE | PREG_UNMATCHED_AS_NULL));
  if (!global) {
    int rc = regex_exec(re, s, (size_t)off, 0);
    if (rc < 0 && rc != PCRE2_ERROR_NOMATCH) {
      if (nargs > 2) {
        PV e = {0};
        set_parr(&e, new_arr(1));
        set_out(&args[2], e);
      }
      set_bool(r, 0);
      return;
    }
    if (nargs > 2) {
      PV m = {0};
      set_parr(&m, rc > 0 ? match_array(re, s, rc, sub_flags) : new_arr(1));
      set_out(&args[2], m);
    }
    set_long(r, rc > 0);
    return;
  }
  /* preg_match_all */
  PArr **sets = NULL, *list = NULL;
  if (order == PREG_PATTERN_ORDER) {
    sets = xalloc(sizeof(PArr *) * re->ncap);
    for (uint32_t i = 0; i < re->ncap; i++) sets[i] = new_arr(4);
  } else {
    list = new_arr(4);
  }
  int64_t matches = 0;
  size_t pos = (size_t)off;
  uint32_t opts = 0;
  for (;;) {
    int rc = regex_exec(re, s, pos, opts);
    if (rc == PCRE2_ERROR_NOMATCH) {
      if ((opts & PCRE2_NOTEMPTY_ATSTART) && pos < (size_t)s->len) {
        pos += unit_len(re, s, pos);
        opts = 0;
        continue;
      }
      break;
    }
    if (rc < 0) {
      set_bool(r, 0);
      return;
    }
    matches++;
    PCRE2_SIZE *ov = pcre2_get_ovector_pointer(mdata);
    if (sets) {
      for (uint32_t i = 0; i < re->ncap; i++) {
        PV v = {0};
        if (i < (uint32_t)rc) {
          group_value(&v, s, ov, i, sub_flags);
        } else {
          PCRE2_SIZE unset[2] = {PCRE2_UNSET, PCRE2_UNSET};
          group_value(&v, s, unset, 0, sub_flags);
        }
        *arr_append(sets[i]) = v;
      }
    } else {
      set_parr(arr_append(list), match_array(re, s, rc, sub_flags));
    }
    size_t mstart = ov[0], mend = ov[1];
    pos = mend;
    opts = mstart == mend ? PCRE2_NOTEMPTY_ATSTART | PCRE2_ANCHORED : 0;
  }
  if (nargs > 2) {
    PV m = {0};
    if (sets) {
      PArr *a = new_arr(re->ncap * 2 + 1);
      for (uint32_t i = 0; i < re->ncap; i++) {
        PV v = {0};
        set_parr(&v, sets[i]);
        if (re->names && re->names[i]) *arr_set_cstr(a, re->names[i]->s) = pv_copy(&v);
        PV k = {0};
        set_long(&k, i);
        *arr_lookup_w(a, &k) = v;
      }
      set_parr(&m, a);
    } else {
      set_parr(&m, list);
    }
    set_out(&args[2], m);
  }
  set_long(r, matches);
}

/* php's preg_get_backref: \N, $N, ${N} (N one or two digits) at *P. */
static int backref(const char **p, const char *end, int *ref) {
  const char *w = *p;
  int brace = 0;
  if (w + 1 >= end) return 0;
  if (*w == '$' && w[1] == '{') {
    brace = 1;
    w++;
  }
  w++;
  if (w >= end || !isdigit((unsigned char)*w)) return 0;
  *ref = *w++ - '0';
  if (w < end && isdigit((unsigned char)*w)) *ref = *ref * 10 + (*w++ - '0');
  if (brace) {
    if (w >= end || *w != '}') return 0;
    w++;
  }
  *p = w;
  return 1;
}

static void put_replacement(Buf *b, PStr *rep, PStr *s, int count) {
  PCRE2_SIZE *ov = pcre2_get_ovector_pointer(mdata);
  const char *w = rep->s, *end = rep->s + rep->len;
  char last = 0;
  while (w < end) {
    if (*w == '\\' || *w == '$') {
      if (last == '\\') {
        b->n--; /* the backslash before escapes this one */
        buf_put(b, w, 1);
        w++;
        last = 0;
        continue;
      }
      int ref;
      if (backref(&w, end, &ref)) {
        if (ref < count && ov[2 * ref] != PCRE2_UNSET) buf_put(b, s->s + ov[2 * ref], (int64_t)(ov[2 * ref + 1] - ov[2 * ref]));
        last = 0;
        continue;
      }
    }
    buf_put(b, w, 1);
    last = *w++;
  }
}

/* One pattern over one subject: REP (a string) or CB (a callback); NULL after an error. */
static PStr *replace_one(Regex *re, PStr *s, PStr *rep, PCall *cb, int cb_flags, int64_t limit, int64_t *count) {
  Buf b = {0};
  size_t pos = 0, last_end = 0;
  uint32_t opts = 0;
  for (;;) {
    int rc = limit != 0 ? regex_exec(re, s, pos, opts) : PCRE2_ERROR_NOMATCH;
    if (rc == PCRE2_ERROR_NOMATCH) {
      if (limit != 0 && (opts & PCRE2_NOTEMPTY_ATSTART) && pos < (size_t)s->len) {
        pos += unit_len(re, s, pos);
        opts = 0;
        continue;
      }
      break;
    }
    if (rc < 0) return NULL;
    PCRE2_SIZE *ov = pcre2_get_ovector_pointer(mdata);
    size_t mstart = ov[0], mend = ov[1];
    buf_put(&b, s->s + last_end, (int64_t)(mstart - last_end));
    if (cb) {
      PV m = {0}, res = {0};
      set_parr(&m, match_array(re, s, rc, cb_flags));
      memset(&res, 0, sizeof res);
      phprt_call(cb, &res, &m, 1);
      PStr *t = to_str(deref(&res));
      buf_put(&b, t->s, t->len);
    } else {
      put_replacement(&b, rep, s, rc);
    }
    (*count)++;
    if (limit > 0) limit--;
    last_end = pos = mend;
    opts = mstart == mend ? PCRE2_NOTEMPTY_ATSTART | PCRE2_ANCHORED : 0;
  }
  buf_put(&b, s->s + last_end, s->len - (int64_t)last_end);
  return buf_str(&b);
}

/* preg_replace / preg_replace_callback over patterns and subjects that may be arrays. */
static void preg_replace_impl(PV *r, PV *args, int nargs, int callback) {
  preg_error = 0;
  const PV *pat = deref(&args[0]), *rep = deref(&args[1]), *subj = deref(&args[2]);
  int64_t limit = nargs > 3 && deref(&args[3])->tag != PHP_NULL ? get_long(deref(&args[3])) : -1;
  int cb_flags = callback && nargs > 5 ? (int)get_long(deref(&args[5])) : 0;
  int64_t count = 0;
  PCall cb;
  if (callback) phprt_resolve_callable(&cb, rep);
  else if (rep->tag == PHP_ARRAY && pat->tag != PHP_ARRAY)
    fatalf("TypeError", "preg_replace(): Argument #1 ($pattern) must be of type array when argument #2 ($replacement) is an array, string given");
  int nsubj = subj->tag == PHP_ARRAY ? (int)arr(subj)->n : 1;
  PArr *out = subj->tag == PHP_ARRAY ? new_arr(nsubj + 1) : NULL;
  PV result = {0};
  set_null(&result);
  for (int si = 0; si < nsubj; si++) {
    PStr *s;
    if (out) {
      if (arr(subj)->vals[si].tag == PHP_UNDEF) continue;
      s = to_str(deref(&arr(subj)->vals[si]));
    } else {
      s = to_str(subj);
    }
    int fail = 0;
    if (pat->tag == PHP_ARRAY) {
      PArr *pa = arr(pat);
      int64_t ri = 0;
      for (int64_t e = 0; e < pa->n && !fail; e++) {
        if (pa->vals[e].tag == PHP_UNDEF) continue;
        Regex *re = regex_get(to_str(deref(&pa->vals[e])));
        if (!re) {
          fail = 1;
          break;
        }
        PStr *rp = NULL;
        if (!callback) {
          if (rep->tag == PHP_ARRAY) {
            PArr *ra = arr(rep);
            while (ri < ra->n && ra->vals[ri].tag == PHP_UNDEF) ri++;
            rp = ri < ra->n ? to_str(deref(&ra->vals[ri++])) : new_str("", 0);
          } else {
            rp = to_str(rep);
          }
        }
        PStr *t = replace_one(re, s, rp, callback ? &cb : NULL, cb_flags, limit, &count);
        if (!t) fail = 1;
        else s = t;
      }
    } else {
      Regex *re = regex_get(to_str(pat));
      PStr *t = re ? replace_one(re, s, callback ? NULL : to_str(rep), callback ? &cb : NULL, cb_flags, limit, &count) : NULL;
      if (!t) fail = 1;
      else s = t;
    }
    if (out) {
      if (!fail) set_pstr(arr_lookup_w(out, &arr(subj)->keys[si]), s);
    } else if (!fail) {
      set_pstr(&result, s);
    }
  }
  if (out) set_parr(&result, out);
  if (nargs > 4) {
    PV c = {0};
    set_long(&c, count);
    set_out(&args[4], c);
  }
  *r = result;
}

static void split_piece(PArr *a, PStr *s, size_t from, size_t to, int offsets) {
  PV v = {0};
  set_pstr(&v, new_str(s->s + from, (int64_t)(to - from)));
  if (offsets) {
    PArr *pair = new_arr(2);
    *arr_append(pair) = v;
    set_long(arr_append(pair), (int64_t)from);
    set_parr(arr_append(a), pair);
  } else {
    *arr_append(a) = v;
  }
}

static void preg_split_impl(PV *r, PV *args, int nargs) {
  preg_error = 0;
  Regex *re = regex_get(to_str(deref(&args[0])));
  if (!re) {
    set_bool(r, 0);
    return;
  }
  PStr *s = subject_str(&args[1]);
  int64_t limit = nargs > 2 && deref(&args[2])->tag != PHP_NULL ? get_long(deref(&args[2])) : -1;
  int64_t flags = nargs > 3 ? get_long(deref(&args[3])) : 0;
  int no_empty = flags & PREG_SPLIT_NO_EMPTY, delim = flags & PREG_SPLIT_DELIM_CAPTURE,
      offs = flags & PREG_SPLIT_OFFSET_CAPTURE;
  if (limit == 0) limit = -1;
  PArr *a = new_arr(8);
  size_t last = 0, pos = 0;
  if (limit != 1) {
    for (;;) {
      if (limit != -1 && limit <= 1) break;
      int rc = regex_exec(re, s, pos, 0);
      if (rc == PCRE2_ERROR_NOMATCH) break;
      if (rc < 0) {
        set_bool(r, 0);
        return;
      }
    matched:;
      PCRE2_SIZE *ov = pcre2_get_ovector_pointer(mdata);
      if (ov[1] < ov[0]) break;
      if (!no_empty || ov[0] != last) {
        split_piece(a, s, last, ov[0], offs);
        if (limit != -1) limit--;
      }
      if (delim)
        for (int i = 1; i < rc; i++)
          if (ov[2 * i] != PCRE2_UNSET && (!no_empty || ov[2 * i] != ov[2 * i + 1]))
            split_piece(a, s, ov[2 * i], ov[2 * i + 1], offs);
      pos = last = ov[1];
      if (ov[0] == ov[1]) {
        if (limit != -1 && limit <= 1) break;
        rc = regex_exec(re, s, pos, PCRE2_NOTEMPTY_ATSTART | PCRE2_ANCHORED);
        if (rc >= 0) goto matched;
        if (rc != PCRE2_ERROR_NOMATCH) {
          set_bool(r, 0);
          return;
        }
        if (pos < (size_t)s->len) pos += unit_len(re, s, pos);
        else break;
      }
    }
  }
  if (!no_empty || last < (size_t)s->len) split_piece(a, s, last, (size_t)s->len, offs);
  set_parr(r, a);
}

static int pcre_builtin(int id, PV *r, PV *args, int nargs) {
  switch (id) {
    case B_PREG_MATCH: preg_fn = "preg_match"; preg_match_impl(r, args, nargs, 0); return 1;
    case B_PREG_MATCH_ALL: preg_fn = "preg_match_all"; preg_match_impl(r, args, nargs, 1); return 1;
    case B_PREG_REPLACE: preg_fn = "preg_replace"; preg_replace_impl(r, args, nargs, 0); return 1;
    case B_PREG_REPLACE_CALLBACK: preg_fn = "preg_replace_callback"; preg_replace_impl(r, args, nargs, 1); return 1;
    case B_PREG_SPLIT: preg_fn = "preg_split"; preg_split_impl(r, args, nargs); return 1;
    case B_PREG_QUOTE: {
      PStr *s = to_str(deref(&args[0]));
      char dl = 0;
      if (nargs > 1 && deref(&args[1])->tag != PHP_NULL) {
        PStr *d = to_str(deref(&args[1]));
        if (d->len) dl = d->s[0];
      }
      Buf b = {0};
      for (int64_t i = 0; i < s->len; i++) {
        char c = s->s[i];
        if (c == 0) {
          buf_puts(&b, "\\000");
          continue;
        }
        if (strchr(".\\+*?[^]$(){}=!><|:-#", c) || (dl && c == dl)) buf_put(&b, "\\", 1);
        buf_put(&b, &c, 1);
      }
      set_pstr(r, buf_str(&b));
      return 1;
    }
    case B_PREG_GREP: {
      preg_fn = "preg_grep";
      preg_error = 0;
      Regex *re = regex_get(to_str(deref(&args[0])));
      if (!re) {
        set_bool(r, 0);
        return 1;
      }
      const PV *in = deref(&args[1]);
      if (in->tag != PHP_ARRAY)
        fatalf("TypeError", "preg_grep(): Argument #2 ($array) must be of type array, %s given", type_name(in));
      int invert = nargs > 2 && (get_long(deref(&args[2])) & 1);
      PArr *a = arr(in), *o = new_arr(a->n + 1);
      for (int64_t e = 0; e < a->n; e++) {
        if (a->vals[e].tag == PHP_UNDEF) continue;
        int rc = regex_exec(re, to_str(deref(&a->vals[e])), 0, 0);
        if ((rc > 0) != invert) *arr_lookup_w(o, &a->keys[e]) = pv_copy(&a->vals[e]);
      }
      set_parr(r, o);
      return 1;
    }
    case B_PREG_LAST_ERROR: set_long(r, preg_error); return 1;
    case B_PREG_LAST_ERROR_MSG: {
      static const char *msgs[] = {"No error", "Internal error", "Backtrack limit exhausted",
                                   "Recursion limit exhausted", "Malformed UTF-8 characters, possibly incorrectly encoded",
                                   "The offset did not correspond to the beginning of a valid UTF-8 code point",
                                   "JIT stack limit exhausted"};
      set_pstr(r, cstr(preg_error >= 0 && preg_error <= 6 ? msgs[preg_error] : "Internal error"));
      return 1;
    }
    default: return 0;
  }
}
