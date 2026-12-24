/* mrbrt_gem_sprintf.c: the builtins of mruby-sprintf (Kernel#format and sprintf, String#%), a part of the runtime
 * (mrbrt_internal.h). mrbrt.c #includes it; with -DMRBBC_SEPARATE_GEMS=1 it is an object of its own, which a build
 * without the gem leaves out. */
#include "mrbrt_internal.h"

/* sprintf, as CRuby's Kernel#format and String#%: the literal text of fmt, %% as %, and each conversion
 * %[flags][width][.precision]type of the next argument. Flags: - (left), + and space (a sign), 0 (zero padding), # (the
 * alternate form: 0x, 0b, 0 and a kept point). The width and precision are digits or * (the next argument). Types: d i u
 * (an Integer; a Float is truncated), x X o b B (an Integer's digits; a negative one only with a sign flag), f e E g G a A
 * (a Float), s (to_s) p (inspect) and c (an Integer's character or a String's first). A String's width counts characters
 * of a UTF-8 String. A Bignum and the two's complement digits of a negative number
 * without a sign flag are not lowered. */
static int64_t fmt_int_arg(const MV *v) {
  char msg[160];
  MV made = nil_value();
  if (conv_obj(&made, v, "to_int", MRBBC_INT, "Integer") || conv_obj(&made, v, "to_i", MRBBC_INT, "Integer")) return int_of(&made);
  if (tag_of(v) == MRBBC_INT) return int_of(v);
  if (tag_of(v) == MRBBC_FLT) {
    double d = flt_of(v);
    if (d != d || d >= 9.2233720368547758e18 || d < -9.2233720368547758e18)
      mrbbc_raise("NotImplementedError", "format of a Float outside the Integer range is not lowered yet");
    return (int64_t)d;
  }
  if (tag_of(v) == MRBBC_BIG) mrbbc_raise("NotImplementedError", "format of a Bignum is not lowered yet");
  if (tag_of(v) == MRBBC_STR) {
    MV parsed;
    kernel_integer_str(&parsed, v, 0, 1);
    if (tag_of(&parsed) == MRBBC_INT) return int_of(&parsed);
    mrbbc_raise("NotImplementedError", "format of a Bignum is not lowered yet");
  }
  snprintf(msg, sizeof msg, "can't convert %s into Integer", type_text(v));
  mrbbc_raise("TypeError", msg);
  return 0;
}

static double fmt_flt_arg(const MV *v) {
  char msg[160];
  if (tag_of(v) == MRBBC_FLT) return flt_of(v);
  if (tag_of(v) == MRBBC_INT) return (double)int_of(v);
  if (tag_of(v) == MRBBC_BIG) return big_double_mv(v);
  if (tag_of(v) == MRBBC_STR) {
    MV parsed;
    kernel_float(&parsed, v, 1);
    return flt_of(&parsed);
  }
  snprintf(msg, sizeof msg, "can't convert %s into Float", type_text(v));
  mrbbc_raise("TypeError", msg);
  return 0;
}

/* text (n bytes, chars characters) padded to width: left, or right with spaces or (zero) zeros after the sign/prefix of
 * length pre. */
static void fmt_pad(Buf *b, const char *text, long n, long chars, long width, int left, int zero, long pre) {
  long pad = width > chars ? width - chars : 0, i;
  if (left) {
    buf_put(b, text, (size_t)n);
    for (i = 0; i < pad; i++) buf_char(b, ' ');
  } else if (zero) {
    buf_put(b, text, (size_t)pre);
    for (i = 0; i < pad; i++) buf_char(b, '0');
    buf_put(b, text + pre, (size_t)(n - pre));
  } else {
    for (i = 0; i < pad; i++) buf_char(b, ' ');
    buf_put(b, text, (size_t)n);
  }
}

static long fmt_chars(const MStr *s, long n) {
  long i, c = 0;
  if (s->enc != MRBBC_ENC_UTF8) return n;
  for (i = 0; i < n; i++) if (((unsigned char)s->p[i] & 0xc0) != 0x80) c++;
  return c;
}

/* Named arguments are symbol keys in the single hash argument. unnumbered is the count of unnumbered arguments taken
 * so far and numbered whether a numbered one was: a name after either is refused as mruby's check_name_arg does, with
 * the name and its brackets in the message. */
static MV fmt_named_arg(const MV *args, const MStr *fmt, long *pos, char closer, long unnumbered, int numbered) {
  long start = *pos, end = start, key_id, index;
  int shown;
  char *name, msg[160];
  const MV *arg;
  while (end < fmt->len && fmt->p[end] != closer) end++;
  if (end == fmt->len) mrbbc_raise("ArgumentError", "malformed name - unmatched parenthesis");
  *pos = end + 1;
  shown = (int)((end - start + 2) < 100 ? end - start + 2 : 100);   /* the name with its brackets */
  if (unnumbered > 0) {
    snprintf(msg, sizeof msg, "named%.*s after unnumbered(%ld)", shown, fmt->p + start - 1, unnumbered);
    mrbbc_raise("ArgumentError", msg);
  }
  if (numbered) {
    snprintf(msg, sizeof msg, "named%.*s after numbered", shown, fmt->p + start - 1);
    mrbbc_raise("ArgumentError", msg);
  }
  if (ary_of(args)->len != 1 || tag_of(&ary_of(args)->items[0]) != MRBBC_HASH)
    mrbbc_raise("ArgumentError", "one hash required");
  arg = &ary_of(args)->items[0];
  name = alloc((size_t)(end - start + 1));
  memcpy(name, fmt->p + start, (size_t)(end - start));
  name[end - start] = '\0';
  key_id = intern_lookup(name);
  free(name);
  if (key_id >= 0) {
    MV key = sym_value(key_id);
    index = hash_index(hash_of(arg), &key);
    if (index >= 0) return hash_of(arg)->vals[index];
  }
  snprintf(msg, sizeof msg, "key%.*s not found", shown, fmt->p + start - 1);
  mrbbc_raise("KeyError", msg);
  return nil_value();
}

/* argv[0 .. argc-1] are the arguments (argv is an Array value's items, read again after each call that may allocate). */
static void format_into(MV *dst, const MV *fmt, const MV *args) {
  MV roots[2];
  MrbbcGCFrame frame;
  Buf b = BUF_INIT;
  long i = 0, next = 0;
  const char *style = NULL;
  unsigned char enc;
  char msg[128];
  fmt = conv_arg(fmt, MRBBC_STR);
  enc = str_of(fmt)->enc;
  mrbbc_gc_enter(&frame, roots, 2);
  mv_fstore(&roots[0], *fmt);
  mv_fstore(&roots[1], *args);
#define FMT_NEXT() (style ? (snprintf(msg, sizeof msg, "unnumbered(%ld) mixed with %s", next + 1, style), \
                             mrbbc_raise("ArgumentError", msg), nil_value()) : \
                    next < ary_of(&roots[1])->len ? ary_of(&roots[1])->items[next++] : \
                    (mrbbc_raise("ArgumentError", "too few arguments"), nil_value()))
  while (i < str_of(&roots[0])->len) {
    const MStr *f = str_of(&roots[0]);
    char c = f->p[i++];
    int left = 0, plus = 0, space = 0, zero = 0, alt = 0, has_prec = 0;
    long width = 0, prec = 0, index = -1, scan;
    int has_arg = 0;
    char conv;
    MV arg;
    if (c != '%') { buf_char(&b, c); continue; }
    scan = i;
    while (scan < f->len && f->p[scan] >= '0' && f->p[scan] <= '9') scan++;
    if (scan > i && scan < f->len && f->p[scan] == '$') {
      /* mruby's check_pos_arg, then GETNTHARG: the order and the messages of its refusals */
      index = 0;
      while (i < scan) {
        if (index < 100000000) index = index * 10 + f->p[i] - '0';
        i++;
      }
      if (next != 0) {
        snprintf(msg, sizeof msg, "numbered(%ld) after unnumbered(%ld)", index, next);
        mrbbc_raise("ArgumentError", msg);
      }
      if (style && strcmp(style, "named") == 0) {
        snprintf(msg, sizeof msg, "numbered(%ld) after named", index);
        mrbbc_raise("ArgumentError", msg);
      }
      if (index < 1) {
        snprintf(msg, sizeof msg, "invalid index - %ld$", index);
        mrbbc_raise("ArgumentError", msg);
      }
      if (index > ary_of(&roots[1])->len) mrbbc_raise("ArgumentError", "too few arguments");
      style = "numbered";
      arg = ary_of(&roots[1])->items[index - 1];
      has_arg = 1;
      i++;
    } else if (i < f->len && f->p[i] == '<') {
      i++;
      arg = fmt_named_arg(&roots[1], f, &i, '>', next, style && strcmp(style, "numbered") == 0);
      style = "named";
      has_arg = 1;
    }
    for (; i < f->len; i++) {
      char fl = f->p[i];
      if (fl == '-') left = 1;
      else if (fl == '+') plus = 1;
      else if (fl == ' ') space = 1;
      else if (fl == '0') zero = 1;
      else if (fl == '#') alt = 1;
      else break;
    }
    if (i < f->len && f->p[i] == '*') {
      MV w = FMT_NEXT();
      width = (long)fmt_int_arg(&w);
      if (width < 0) { left = 1; width = -width; }
      i++;
    } else {
      while (i < f->len && f->p[i] >= '0' && f->p[i] <= '9') {
        if (width > (1L << 24)) mrbbc_raise("ArgumentError", "width too big");
        width = width * 10 + (f->p[i++] - '0');
      }
    }
    if (i < f->len && f->p[i] == '.') {
      has_prec = 1;
      i++;
      if (i < f->len && f->p[i] == '*') {
        MV p = FMT_NEXT();
        prec = (long)fmt_int_arg(&p);
        if (prec < 0) has_prec = 0;
        i++;
      } else {
        while (i < f->len && f->p[i] >= '0' && f->p[i] <= '9') {
          if (prec > (1L << 24)) mrbbc_raise("ArgumentError", "precision too big");
          prec = prec * 10 + (f->p[i++] - '0');
        }
      }
    }
    f = str_of(&roots[0]);
    if (i >= f->len) {
      if (width == 0 && !has_prec && !left && !plus && !space && !zero && !alt) {
        buf_char(&b, '%');
        break;
      }
      mrbbc_raise("ArgumentError", "malformed format string - %*[0-9]");
    }
    conv = f->p[i++];
    if (conv == '%') {
      buf_char(&b, '%');
      continue;
    }
    if (!has_arg && (conv == '<' || conv == '{')) {
      arg = fmt_named_arg(&roots[1], f, &i, conv == '<' ? '>' : '}', next, style && strcmp(style, "numbered") == 0);
      style = "named";
      has_arg = 1;
      if (conv == '{') conv = 's';
      else {
        if (i >= f->len) mrbbc_raise("ArgumentError", "malformed format string");
        conv = f->p[i++];
      }
    }
    if (conv == '\n' || conv == '\0') {
      buf_char(&b, '%');
      buf_char(&b, conv);
      continue;
    }
    if (!has_arg) arg = FMT_NEXT();
    switch (conv) {
      case 'd': case 'i': case 'u': case 'x': case 'X': case 'o': case 'b': case 'B': {
        int64_t v = fmt_int_arg(&arg);
        int base = conv == 'x' || conv == 'X' ? 16 : conv == 'o' ? 8 : conv == 'b' || conv == 'B' ? 2 : 10;
        const char *digits = conv == 'X' ? "0123456789ABCDEF" : "0123456789abcdef";
        char num[80], text[200];
        long nd = 0, n = 0, pre, k;
        uint64_t u = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
        if (v < 0 && base != 10 && !plus && !space)
          mrbbc_raise("NotImplementedError", "format of a negative number's two's complement digits is not lowered yet");
        do { num[nd++] = digits[u % (uint64_t)base]; u /= (uint64_t)base; } while (u != 0);
        if (has_prec && prec == 0 && v == 0) nd = 0;
        if (v < 0) text[n++] = '-';
        else if (plus) text[n++] = '+';
        else if (space) text[n++] = ' ';
        if (alt && v != 0) {
          if (base == 16) { text[n++] = '0'; text[n++] = conv; }
          else if (base == 2) { text[n++] = '0'; text[n++] = conv; }
          else if (base == 8) text[n++] = '0';
        }
        pre = n;
        if (has_prec) {
          if (prec > 100) mrbbc_raise("NotImplementedError", "format of a precision this large is not lowered yet");
          for (k = nd; k < prec; k++) text[n++] = '0';
        }
        while (nd > 0) text[n++] = num[--nd];
        fmt_pad(&b, text, n, n, width, left, zero && !has_prec, pre);
        break;
      }
      case 'f': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A': {
        double d = fmt_flt_arg(&arg);
        char spec[32], text[512], *big = NULL;
        const char *out;
        long n, pre = 0;
        if (d != d || d == HUGE_VAL || d == -HUGE_VAL) {
          const char *word = d != d ? "NaN" : "Inf";
          n = 0;
          if (d == -HUGE_VAL) text[n++] = '-';
          else if (plus) text[n++] = '+';
          else if (space) text[n++] = ' ';
          memcpy(text + n, word, 3);
          n += 3;
          fmt_pad(&b, text, n, n, width, left, 0, 0);
          break;
        }
        snprintf(spec, sizeof spec, "%%%s%s%s%s.%ld%c", plus ? "+" : "", space ? " " : "", alt ? "#" : "",
                 "", has_prec ? prec : (conv == 'a' || conv == 'A' ? -1L : 6L), conv);
        if (!has_prec && (conv == 'a' || conv == 'A')) snprintf(spec, sizeof spec, "%%%s%s%s%c", plus ? "+" : "", space ? " " : "", alt ? "#" : "", conv);
        n = snprintf(text, sizeof text, spec, d);
        out = text;
        if (n >= (long)sizeof text) {
          big = alloc((size_t)n + 1);
          snprintf(big, (size_t)n + 1, spec, d);
          out = big;
        }
        if (out[0] == '-' || out[0] == '+' || out[0] == ' ') pre = 1;
        if ((conv == 'a' || conv == 'A') && out[pre] == '0' && (out[pre + 1] == 'x' || out[pre + 1] == 'X')) pre += 2;
        fmt_pad(&b, out, n, n, width, left, zero, pre);
        free(big);
        break;
      }
      case 's': case 'p': {
        Buf t = BUF_INIT;
        MV s;
        long n, chars;
        if (conv == 's') {
          s = to_s_string(&arg);
        } else {
          inspect_value(&t, &arg);
          s = new_str_value(t.p ? t.p : "", (long)t.n);
          buf_release(&t);
        }
        n = str_of(&s)->len;
        if (has_prec && prec < n) {
          /* the first prec characters */
          const MStr *ss = str_of(&s);
          long k = 0, cnt = 0;
          if (ss->enc == MRBBC_ENC_UTF8) {
            while (k < ss->len && cnt < prec) {
              k++;
              while (k < ss->len && ((unsigned char)ss->p[k] & 0xc0) == 0x80) k++;
              cnt++;
            }
            n = k;
          } else {
            n = prec;
          }
        }
        chars = fmt_chars(str_of(&s), n);
        if (str_of(&s)->enc == MRBBC_ENC_UTF8 && enc == MRBBC_ENC_USASCII) enc = MRBBC_ENC_UTF8;
        fmt_pad(&b, str_of(&s)->p, n, chars, width, left, 0, 0);
        break;
      }
      case 'c': {
        unsigned char u[4];
        long n;
        if (tag_of(&arg) == MRBBC_STR) {
          const MStr *ss = str_of(&arg);
          n = ss->len == 0 ? 0 : 1;
          if (ss->enc == MRBBC_ENC_UTF8) while (n < ss->len && ((unsigned char)ss->p[n] & 0xc0) == 0x80) n++;
          fmt_pad(&b, ss->p, n, n ? 1 : 0, width, left, 0, 0);
        } else {
          int64_t cp = fmt_int_arg(&arg);
          if (cp < 0 || cp > 0x10ffff) mrbbc_raise("RangeError", "invalid character");
          if (cp < 0x80 || enc != MRBBC_ENC_UTF8) {
            if (cp > 0xff) mrbbc_raise("RangeError", "invalid character");
            u[0] = (unsigned char)cp;
            n = 1;
          } else {
            n = utf8_encode(u, cp);
          }
          fmt_pad(&b, (const char *)u, n, 1, width, left, 0, 0);
        }
        break;
      }
      default:
        snprintf(msg, sizeof msg, "malformed format string - %%%c", conv);
        mrbbc_raise("ArgumentError", msg);
    }
  }
#undef FMT_NEXT
  mv_fstore(dst, new_str_enc(enc, b.p ? b.p : "", b.p ? (long)b.n : 0));
  buf_release(&b);
  mrbbc_gc_leave(&frame);
}

/* Kernel#format(fmt, arg) of one argument (the lowering's earlier entry). */
void mrbbc_format(MV *dst, const MV *fmt, const MV *arg) {
  MV args = new_ary_value(1);
  int mark = gc_protect(&args);
  mrbbc_ary_push(&args, arg);
  format_into(dst, fmt, &args);
  gc_unprotect(mark);
}

/* Kernel#format(fmt, *args): argv[1] is the format and argv[2 .. argc] the arguments (argv[0], the receiver, is unused). */
void mrbbc_format_argv(MV *dst, const MV *argv, long argc) {
  MV roots[2];
  MrbbcGCFrame frame;
  long i;
  if (argc < 1) mrbbc_raise("ArgumentError", "too few arguments");
  mrbbc_gc_enter(&frame, roots, 2);
  mv_fstore(&roots[0], argv[1]);
  mv_fstore(&roots[1], new_ary_value(argc));
  for (i = 2; i <= argc; i++) mrbbc_ary_push(&roots[1], &argv[i]);
  format_into(dst, &roots[0], &roots[1]);
  mrbbc_gc_leave(&frame);
}

/* String#%(arg): an Array's elements are the arguments, any other value is the one argument. */
#if !defined(MRBBC_USED_MOD) || MRBBC_USED_MOD || MRBBC_SEPARATE_GEMS
RT_SHARED void str_format(MV *dst, const MV *fmt, const MV *arg) {
  if (tag_of(arg) == MRBBC_ARY) {
    MV copy = *arg;
    format_into(dst, fmt, &copy);
  } else {
    MV made = nil_value();
    if (conv_obj(&made, arg, "to_ary", MRBBC_ARY, "Array")) format_into(dst, fmt, &made);
    else mrbbc_format(dst, fmt, arg);
  }
}
#endif
