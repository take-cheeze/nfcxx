/* mrbrt_gem_pack.c: the builtins of mruby-pack (Array#pack, String#unpack and unpack1), a part of the runtime
 * (mrbrt_internal.h). mrbrt.c #includes it; with -DMRBBC_SEPARATE_GEMS=1 it is an object of its own, which a build
 * without the gem leaves out. */
#include "mrbrt_internal.h"

/* Array#pack and String#unpack: a directive interpreter, as CRuby's for these directives. Integers: C c (8 bits), S s v n (16),
 * L l V N I i (32), Q q J j (64); S s L l I i Q q J j take _ or ! (native size: L and l are then MRBBC_PACK_LONG bytes,
 * 8 unless the build says 4, a program written for 32-bit Windows as RPG Maker's scripts are) and < or >
 * (little- or big-endian; the default, as for v and V, is the host's little-endian order; n and N are big-endian).
 * U: a UTF-8 code point. Floats: e (32-bit little-endian), E (64-bit little-endian), g G (big-endian), f F (32-bit native),
 * d D (64-bit native). x: a NUL byte (pack) or a skipped byte (unpack). Each takes a count or * (every remaining element, or
 * byte); spaces between directives are ignored. The packed String is ASCII-8BIT, or UTF-8 when its first directive is U.
 * H and h: a String of hex digits (high or low nibble first); m: base64. Strings: a (NUL padded), A (space padded; unpack strips trailing spaces and NULs) and Z (NUL padded; unpack stops
 * at the first NUL), whose count is a width in bytes (* the whole String; pack's Z* adds a NUL).
 * @: an absolute offset (pack pads with NULs or cuts the String there; unpack moves there). Other directives (B b M u w, X, P p) are not lowered. */
#ifndef MRBBC_PACK_LONG
#define MRBBC_PACK_LONG 8
#endif
typedef struct PackDir { char ch; int size, sign, big, flt; long count; int star, str; } PackDir;

/* The next directive of fmt at *pos (0 at the end). */
static int pack_next(const MStr *fmt, long *pos, PackDir *d) {
  long i = *pos;
  char msg[96];
  while (i < fmt->len && (fmt->p[i] == ' ' || fmt->p[i] == '\t' || fmt->p[i] == '\n')) i++;
  if (i >= fmt->len) { *pos = i; return 0; }
  memset(d, 0, sizeof *d);
  d->ch = fmt->p[i++];
  switch (d->ch) {
    case 'C': d->size = 1; break;
    case 'c': d->size = 1; d->sign = 1; break;
    case 'S': case 'v': d->size = 2; break;
    case 's': d->size = 2; d->sign = 1; break;
    case 'n': d->size = 2; d->big = 1; break;
    case 'L': case 'V': case 'I': d->size = 4; break;
    case 'l': case 'i': d->size = 4; d->sign = 1; break;
    case 'N': d->size = 4; d->big = 1; break;
    case 'Q': case 'J': d->size = 8; break;
    case 'q': case 'j': d->size = 8; d->sign = 1; break;
    case 'U': d->size = 0; break;
    case 'e': case 'f': case 'F': d->size = 4; d->flt = 1; break;
    case 'g': d->size = 4; d->flt = 1; d->big = 1; break;
    case 'E': case 'd': case 'D': d->size = 8; d->flt = 1; break;
    case 'G': d->size = 8; d->flt = 1; d->big = 1; break;
    case 'x': d->size = 1; break;
    case '@': d->size = 0; break; /* the absolute offset of the count: pack pads with NULs or cuts, unpack moves there */
    case 'H': case 'h': d->size = 0; break; /* a hex String (pack only): its count is of nibbles */
    case 'm': d->size = 0; break; /* base64 of a String: pack's count is the bytes of a line, m0 unbroken (unpack: strict) */
    case 'a': case 'A': case 'Z': d->size = 1; d->str = 1; break;
    default:
      snprintf(msg, sizeof msg, "pack/unpack directive '%c' is not lowered yet", d->ch);
      mrbbc_raise("NotImplementedError", msg);
  }
  while (i < fmt->len && strchr("_!<>", fmt->p[i])) {
    char m = fmt->p[i++];
    if (!strchr("SsLlIiQqJj", d->ch)) {
      snprintf(msg, sizeof msg, "'%c' allowed only after types sSiIlLqQjJ", m);
      mrbbc_raise("ArgumentError", msg);
    }
    if (m == '<') d->big = 0;
    else if (m == '>') d->big = 1;
    else if (d->ch == 'L' || d->ch == 'l') d->size = MRBBC_PACK_LONG;
  }
  d->count = 1;
  if (i < fmt->len && fmt->p[i] == '*') {
    d->star = 1;
    i++;
  } else if (i < fmt->len && fmt->p[i] >= '0' && fmt->p[i] <= '9') {
    d->count = 0;
    while (i < fmt->len && fmt->p[i] >= '0' && fmt->p[i] <= '9') {
      if (d->count > (1L << 24)) mrbbc_raise("RangeError", "pack length too big");
      d->count = d->count * 10 + (fmt->p[i++] - '0');
    }
  }
  *pos = i;
  return 1;
}

static const MStr *pack_fmt(const MV *fmt) {
  fmt = conv_arg(fmt, MRBBC_STR);
  return str_of(fmt);
}

void mrbbc_pack(MV *dst, const MV *recv, const MV *fmt_v) {
  MV out;
  const MStr *fmt;
  PackDir d;
  long pos = 0, item = 0, k, first = 1;
  unsigned char enc = MRBBC_ENC_BINARY;
  int mark;
  if (tag_of(recv) != MRBBC_ARY) mrbbc_no_method(recv, "pack");
  fmt = pack_fmt(fmt_v);
  out = new_str_enc(MRBBC_ENC_BINARY, "", 0);
  mark = gc_protect(&out);
  while (pack_next(fmt, &pos, &d)) {
    long count = d.star ? (d.ch == 'x' ? 0 : ary_of(recv)->len - item) : d.count;
    if (first && d.ch == 'U') enc = MRBBC_ENC_UTF8;
    first = 0;
    if (d.ch == '@') {
      long want = d.star ? 0 : d.count, have = str_of(&out)->len;
      if (want < have) str_of(&out)->len = want;
      for (; have < want; have++) mrbbc_str_append(&out, "", 1);
      continue;
    }
    if (d.str) {
      /* a, A, Z: one String element, its bytes cut or padded to the width */
      const MV *v;
      long have, width, pad;
      if (item >= ary_of(recv)->len) mrbbc_raise("ArgumentError", "too few arguments");
      v = &ary_of(recv)->items[item++];
      v = conv_arg(v, MRBBC_STR);
      have = str_of(v)->len;
      width = d.star ? have + (d.ch == 'Z' ? 1 : 0) : d.count;
      if (have > width) have = width;
      mrbbc_str_append(&out, str_of(v)->p, have);
      for (pad = have; pad < width; pad++) mrbbc_str_append(&out, d.ch == 'A' ? " " : "", 1);
      continue;
    }
    if (d.ch == 'm') {
      /* one String in base64 (RFC 2045): lines of count / 3 * 3 bytes (45 for a count under 3 or none), each ended by a
       * newline; m0 is one unbroken line */
      static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
      const MV *v;
      long len, line, i, at = 0;
      if (item >= ary_of(recv)->len) mrbbc_raise("ArgumentError", "too few arguments");
      v = &ary_of(recv)->items[item++];
      v = conv_arg(v, MRBBC_STR);
      len = str_of(v)->len;
      line = !d.star && d.count == 0 ? 0 : (d.star || d.count < 3 ? 45 : d.count / 3 * 3);
      while (at < len) {
        long end = line == 0 || len - at < line ? len : at + line;
        for (i = at; i < end; i += 3) {
          const unsigned char *p = (const unsigned char *)str_of(v)->p + i;
          long left = end - i;
          char q[4];
          q[0] = b64[p[0] >> 2];
          q[1] = b64[((p[0] & 3) << 4) | (left > 1 ? p[1] >> 4 : 0)];
          q[2] = left > 1 ? b64[((p[1] & 15) << 2) | (left > 2 ? p[2] >> 6 : 0)] : '=';
          q[3] = left > 2 ? b64[p[2] & 63] : '=';
          mrbbc_str_append(&out, q, 4);
        }
        if (line != 0) mrbbc_str_append(&out, "\n", 1);
        at = end;
      }
      continue;
    }
    if (d.ch == 'H' || d.ch == 'h') {
      /* one String of hex digits, high nibble first (H) or low first (h); count nibbles (* all), missing ones are 0, as
       * CRuby's (a letter is its low four bits plus 9) */
      const MV *v;
      const MStr *t;
      long nib, i;
      if (item >= ary_of(recv)->len) mrbbc_raise("ArgumentError", "too few arguments");
      v = &ary_of(recv)->items[item++];
      v = conv_arg(v, MRBBC_STR);
      t = str_of(v);
      nib = d.star ? t->len : count;
      for (i = 0; i < nib; i += 2) {
        unsigned char hi = 0, lo = 0, ch;
        int j;
        for (j = 0; j < 2 && i + j < nib; j++) {
          unsigned char c = i + j < t->len ? (unsigned char)t->p[i + j] : 0;
          unsigned char x = (unsigned char)(((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) ? ((c & 15) + 9) & 15 : c & 15);
          if (j == 0) hi = x; else lo = x;
        }
        ch = d.ch == 'H' ? (unsigned char)(hi << 4 | lo) : (unsigned char)(lo << 4 | hi);
        mrbbc_str_append(&out, (const char *)&ch, 1);
      }
      continue;
    }
    for (k = 0; k < count; k++) {
      unsigned char buf[8];
      const MV *v;
      int b;
      if (d.ch == 'x') {
        mrbbc_str_append(&out, "", 1);
        continue;
      }
      if (item >= ary_of(recv)->len) mrbbc_raise("ArgumentError", "too few arguments");
      v = &ary_of(recv)->items[item++];
      if (d.ch == 'U') {
        unsigned char u[4];
        int64_t cp;
        if (tag_of(v) == MRBBC_FLT) cp = (int64_t)flt_of(v);
        else if (tag_of(v) == MRBBC_INT) cp = int_of(v);
        else cp = int_arg(v);
        if (cp < 0 || cp > 0x10ffff) mrbbc_raise("RangeError", "pack(U): value out of range");
        mrbbc_str_append(&out, (const char *)u, utf8_encode(u, cp));
        continue;
      }
      if (d.flt) {
        double x = 0;
        if (tag_of(v) == MRBBC_FLT) x = flt_of(v);
        else if (tag_of(v) == MRBBC_INT) x = (double)int_of(v);
        else if (tag_of(v) == MRBBC_BIG) x = big_double_mv(v);
        else {
          char msg[160];
          snprintf(msg, sizeof msg, "can't convert %s into Float", type_text(v));
          mrbbc_raise("TypeError", msg);
        }
        if (d.size == 4) {
          float f = (float)x;
          uint32_t w;
          memcpy(&w, &f, 4);
          for (b = 0; b < 4; b++) buf[d.big ? 3 - b : b] = (unsigned char)(w >> (8 * b));
        } else {
          uint64_t w;
          memcpy(&w, &x, 8);
          for (b = 0; b < 8; b++) buf[d.big ? 7 - b : b] = (unsigned char)(w >> (8 * b));
        }
      } else {
        uint64_t w = 0;
        if (tag_of(v) == MRBBC_INT) w = (uint64_t)int_of(v);
        else if (tag_of(v) == MRBBC_FLT) w = (uint64_t)(int64_t)flt_of(v);
        else if (tag_of(v) == MRBBC_BIG) { /* (the low bits of its two's complement) */
          const MBig *big = (const MBig *)ptr_of(v);
          w = big->d[0] | (uint64_t)(big->n > 1 ? big->d[1] : 0) << 32;
          if (big->neg) w = 0 - w;
        }
        else w = (uint64_t)int_arg(v);
        for (b = 0; b < d.size; b++) buf[d.big ? d.size - 1 - b : b] = (unsigned char)(w >> (8 * b));
      }
      mrbbc_str_append(&out, (const char *)buf, d.size);
    }
  }
  str_of(&out)->enc = enc;
  gc_unprotect(mark);
  mv_fstore(dst, out);
}

/* The values of unpack pushed onto out, or (one) only the first one, into *first. A short string gives nil for each missing
 * value of a counted directive; a * stops at the end. */
static void unpack_into(MV *out, const MStr *s, const MStr *fmt, int one, MV *first) {
  PackDir d;
  long pos = 0, at = 0, k;
  while (pack_next(fmt, &pos, &d)) {
    if (d.ch == 'H' || d.ch == 'h') {
      /* H (high nibble first) and h (low nibble first): one US-ASCII String of the next count hex digits (* every nibble
       * left), as many as the bytes hold */
      long avail = 2 * (s->len - at), n = d.star ? avail : d.count, i;
      char *hex;
      MV v;
      if (n > avail) n = avail;
      hex = alloc((size_t)n + 1);
      for (i = 0; i < n; i++) {
        const unsigned char byte = (unsigned char)s->p[at + i / 2];
        const int high = (i % 2 == 0) == (d.ch == 'H');
        hex[i] = "0123456789abcdef"[high ? byte >> 4 : byte & 15];
      }
      v = new_str_enc(MRBBC_ENC_USASCII, hex, n);
      free(hex);
      at += (n + 1) / 2;
      if (one) { *first = v; return; }
      mrbbc_ary_push(out, &v);
      continue;
    }
    if (d.ch == 'm') {
      /* base64 (RFC 2045) of the rest of the String into one ASCII-8BIT String, as CRuby's: m skips the bytes outside the
       * alphabet and stops at the first =, and a last group of 2 or 3 digits gives 1 or 2 bytes; m0 (RFC 4648) takes only
       * groups of 4 digits, = padding at the end alone, and no bits set past the data (else ArgumentError "invalid base64") */
      const int strict = !d.star && d.count == 0;
      long n = s->len - at, got = 0, i, digits = 0;
      unsigned long acc = 0;
      char *buf = alloc((size_t)(n / 4 * 3 + 3));
      MV v;
      for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s->p[at + i];
        int x = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52
              : c == '+' ? 62 : c == '/' ? 63 : -1;
        if (x < 0) {
          if (c == '=') break;
          if (strict) { free(buf); mrbbc_raise("ArgumentError", "invalid base64"); }
          continue;
        }
        acc = acc << 6 | (unsigned long)x;
        if (++digits == 4) {
          buf[got++] = (char)(acc >> 16);
          buf[got++] = (char)(acc >> 8);
          buf[got++] = (char)acc;
          acc = 0;
          digits = 0;
        }
      }
      if (strict) {
        /* the padding: 4 - digits ='s to the end of the String, and the bits past the data zero */
        long pad = n - i;
        int ok = digits == 0 ? pad == 0 : digits >= 2 && pad == 4 - digits &&
                 (acc & (digits == 2 ? 15UL : 3UL)) == 0;
        for (; ok && i < n; i++) ok = s->p[at + i] == '=';
        if (!ok) { free(buf); mrbbc_raise("ArgumentError", "invalid base64"); }
      }
      if (digits == 2) buf[got++] = (char)(acc >> 4);
      if (digits == 3) {
        buf[got++] = (char)(acc >> 10);
        buf[got++] = (char)(acc >> 2);
      }
      v = new_str_enc(MRBBC_ENC_BINARY, buf, got);
      free(buf);
      at = s->len;
      if (one) { *first = v; return; }
      mrbbc_ary_push(out, &v);
      continue;
    }
    if (d.str) {
      /* a, A, Z: one ASCII-8BIT String of the next count bytes (* the rest) */
      long n = d.star ? s->len - at : d.count, keep;
      MV v;
      if (n > s->len - at) n = s->len - at;
      keep = n;
      if (d.ch == 'Z') {
        long z;
        for (z = 0; z < n && s->p[at + z] != '\0'; z++) {}
        keep = z;
        if (d.star && z < n) n = z + 1;
      } else if (d.ch == 'A') {
        while (keep > 0 && (s->p[at + keep - 1] == ' ' || s->p[at + keep - 1] == '\0')) keep--;
      }
      v = new_str_enc(MRBBC_ENC_BINARY, s->p + at, keep);
      at += n;
      if (one) { *first = v; return; }
      mrbbc_ary_push(out, &v);
      continue;
    }
    if (d.ch == '@') {
      long want = d.star ? 0 : d.count;
      if (want > s->len) mrbbc_raise("ArgumentError", "@ outside of string");
      at = want;
      continue;
    }
    if (d.ch == 'x') {
      long count = d.star ? 0 : d.count;
      if (at + count > s->len) mrbbc_raise("ArgumentError", "x outside of string");
      at += count;
      continue;
    }
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    if (d.star && !one && !d.flt && !d.big && d.ch != 'U' && (d.size == 4 || d.size == 8)) {
      /* every 4- or 8-byte integer left (`unpack("V*")`), whose number is known */
      const long n = (s->len - at) / d.size;
      ary_reserve(ary_of(out), ary_of(out)->len + n);
      for (k = 0; k < n; k++, at += d.size) {
        MV v;
        if (d.size == 4) {
          uint32_t w;
          memcpy(&w, s->p + at, 4);
          v = int_value(d.sign ? (int64_t)(int32_t)w : (int64_t)w);
        } else {
          uint64_t w;
          memcpy(&w, s->p + at, 8);
          if (d.sign || w <= (uint64_t)INT64_MAX) v = int_value((int64_t)w);
          else int_of_u64(&v, w);
        }
        rc_push_item(&ary_of(out)->items[ary_of(out)->len++], v);  /* (there is room, and the Array is this call's own) */
      }
      continue;
    }
#endif
    for (k = 0; d.star || k < d.count; k++) {
      MV v = nil_value();
      if (d.ch == 'U') {
        if (at >= s->len) {
          if (d.star) break;
        } else {
          v = int_value(utf8_decode((const unsigned char *)s->p, s->len, &at));
        }
      } else if (at + d.size > s->len) {
        if (d.star) break;  /* the bytes left stay for the next directive (CRuby and mruby read them there) */
      } else {
        uint64_t w = 0;
        int b;
        for (b = 0; b < d.size; b++) w |= (uint64_t)(unsigned char)s->p[at + (d.big ? d.size - 1 - b : b)] << (8 * b);
        at += d.size;
        if (d.flt) {
          if (d.size == 4) {
            uint32_t w32 = (uint32_t)w;
            float f;
            memcpy(&f, &w32, 4);
            v = flt_value((double)f);
          } else {
            double x;
            memcpy(&x, &w, 8);
            v = flt_value(x);
          }
        } else if (d.sign) {
          int64_t x = d.size == 8 ? (int64_t)w
                                  : (int64_t)(w ^ (1ULL << (8 * d.size - 1))) - (int64_t)(1ULL << (8 * d.size - 1));
          v = int_value(x);
        } else if (d.size == 8 && w > (uint64_t)INT64_MAX) {
          int_of_u64(&v, w);
        } else {
          v = int_value((int64_t)w);
        }
      }
      if (one) { *first = v; return; }
      mrbbc_ary_push(out, &v);
    }
  }
}

void mrbbc_unpack(MV *dst, const MV *recv, const MV *fmt) {
  MV roots[3];
  MrbbcGCFrame frame;
  if (tag_of(recv) != MRBBC_STR) mrbbc_no_method(recv, "unpack");
  mrbbc_gc_enter(&frame, roots, 3);
  mv_fstore(&roots[0], *recv);
  mv_fstore(&roots[2], *fmt);
  mv_fstore(&roots[2], *conv_arg(&roots[2], MRBBC_STR));
  mv_fstore(&roots[1], new_ary_value(0));
  unpack_into(&roots[1], str_of(&roots[0]), str_of(&roots[2]), 0, NULL);
  mv_fstore(dst, roots[1]);
  mrbbc_gc_leave(&frame);
}

void mrbbc_unpack1(MV *dst, const MV *recv, const MV *fmt) {
  MV first = nil_value();
  if (tag_of(recv) != MRBBC_STR) mrbbc_no_method(recv, "unpack1");
  unpack_into(NULL, str_of(recv), pack_fmt(fmt), 1, &first);
  mv_fstore(dst, first);
}
