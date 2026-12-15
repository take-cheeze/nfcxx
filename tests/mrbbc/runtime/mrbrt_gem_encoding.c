/* mrbrt_gem_encoding.c: builtins of mruby-encoding (String#encode and encode!), a part of the runtime (mrbrt_internal.h).
 * mrbrt.c #includes it; with -DMRBBC_SEPARATE_GEMS=1 it is an object of its own, which a build without the gem leaves
 * out. The gem's other builtins (force_encoding, valid_encoding?, ...) share their dispatch with core methods and stay
 * in mrbrt.c. */
#include "mrbrt_internal.h"

/* The keyword option name (a Symbol key of the options hash), or nil when it is absent. */
static MV enc_option(const MV *opts, const char *name) {
  long i;
  if (opts == NULL || tag_of(opts) != MRBBC_HASH) return nil_value();
  for (i = 0; i < hash_of(opts)->len; i++) {
    const MV *key = &hash_of(opts)->keys[i];
    if (tag_of(key) == MRBBC_SYM && strcmp(sym_of(key), name) == 0) return hash_of(opts)->vals[i];
  }
  return nil_value();
}

/* invalid: and undef: take nil (the default: the bytes raise) or :replace. Any other value is an ArgumentError. */
static int enc_replace_option(const MV *opts, const char *name) {
  MV v = enc_option(opts, name);
  if (tag_of(&v) == MRBBC_NIL) return 0;
  if (tag_of(&v) == MRBBC_SYM && strcmp(sym_of(&v), "replace") == 0) return 1;
  {
    char msg[96];
    snprintf(msg, sizeof msg, "unknown value for %s", name);
    mrbbc_raise("ArgumentError", msg);
  }
  return 0;
}

/* The bytes of recv converted to `to`, into out. Converted without a transcoding table, so only these pairs are lowered:
 * the same encoding; UTF-8, BINARY and US-ASCII bytes into the ASCII range (a non-ASCII character is undefined in the
 * target); and BINARY or US-ASCII high bytes into UTF-8 (undefined in BINARY, invalid in US-ASCII). inv (invalid: :replace)
 * replaces each invalid UTF-8 sequence, and each invalid US-ASCII byte, with the target's replacement: U+FFFD into UTF-8, "?"
 * otherwise. undef (undef: :replace) replaces each undefined character or byte the same way. Without a replacement those
 * raise, as CRuby's do (with its own messages, which are not reproduced). */
/* The length of the maximal invalid subpart that starts at p (a lead byte or a byte that cannot start a sequence, and the
 * continuation bytes that a valid prefix of a sequence takes): the unit one replacement stands for. At least 1. */
static long utf8_subpart(const char *p, long n) {
  unsigned char lead = (unsigned char)p[0];
  long need = 1, k, len = 1;
  unsigned char lo = 0x80, hi = 0xBF;
  if (lead >= 0xC2 && lead <= 0xDF) need = 2;
  else if (lead >= 0xE0 && lead <= 0xEF) need = 3;
  else if (lead >= 0xF0 && lead <= 0xF4) need = 4;
  else return 1;
  /* the second byte's range rules out overlong forms, surrogates and code points past U+10FFFF */
  if (lead == 0xE0) lo = 0xA0;
  else if (lead == 0xED) hi = 0x9F;
  else if (lead == 0xF0) lo = 0x90;
  else if (lead == 0xF4) hi = 0x8F;
  for (k = 1; k < need && k < n; k++) {
    unsigned char c = (unsigned char)p[k];
    if (c < (k == 1 ? lo : 0x80) || c > (k == 1 ? hi : 0xBF)) break;
    len++;
  }
  return len;
}

/* The length of the UTF-8 sequence a lead byte starts (1 for a byte no sequence starts with). */
static long utf8_need(unsigned char lead) {
  if (lead >= 0xC2 && lead <= 0xDF) return 2;
  if (lead >= 0xE0 && lead <= 0xEF) return 3;
  if (lead >= 0xF0 && lead <= 0xF4) return 4;
  return 1;
}

static void str_encode_buf(Buf *out, const MV *recv, unsigned char from, unsigned char to, int inv, int undef) {
  const char *p = str_of(recv)->p;
  long n = str_of(recv)->len, i = 0;
  MV scrubbed = nil_value(), nilv = nil_value();
  if (from == to) {
    if (from == MRBBC_ENC_UTF8 && inv) {
      /* the same encoding: its invalid sequences are replaced, one U+FFFD per maximal subpart */
      MV view = *recv;
      /* gc_protect's mark is 0 when nothing else is protected: whether view is protected is its own flag */
      int mark = 0, protect = str_of(recv)->enc != MRBBC_ENC_UTF8;
      if (protect) {
        view = new_str_enc(MRBBC_ENC_UTF8, p, n);
        mark = gc_protect(&view);
      }
      mrbbc_str_scrub(&scrubbed, &view, &nilv, 0);
      if (protect) gc_unprotect(mark);
      p = str_of(&scrubbed)->p;
      n = str_of(&scrubbed)->len;
    }
    if (n > 0) buf_put(out, p, (size_t)n);
    return;
  }
  while (i < n) {
    unsigned char c = (unsigned char)p[i];
    if (c < 0x80) {
      buf_put(out, p + i, 1);
      i++;
      continue;
    }
    if (from == MRBBC_ENC_UTF8) {
      long span = utf8_span(p + i, n - i);
      if (span < 0) {
        /* an invalid subpart: replaced by the target's replacement (the one "?" per subpart, as U+FFFD cannot be stored) */
        if (!inv) {
          /* CRuby's texts: a lone byte that no sequence starts with ("\xFF" on UTF-8); a lead byte whose sequence the string
           * ends inside (incomplete "\xE3\x81" on UTF-8); and a lead byte whose sequence the next byte breaks (the subpart
           * followed by that byte, dumped as String#dump would: "\xE3\x81" followed by "A" on UTF-8) */
          unsigned char b = (unsigned char)p[i];
          long len = utf8_subpart(p + i, n - i);
          char msg[96], bytes[40], next[16];
          if (b < 0xC2 || b > 0xF4) snprintf(msg, sizeof msg, "\"\\x%02X\" on UTF-8", b);
          else if (i + len == n && len < utf8_need(b)) {
            bytes_dump(bytes, sizeof bytes, p + i, len);
            snprintf(msg, sizeof msg, "incomplete \"%s\" on UTF-8", bytes);
          } else {
            bytes_dump(bytes, sizeof bytes, p + i, len);
            bytes_dump(next, sizeof next, p + i + len, 1);
            snprintf(msg, sizeof msg, "\"%s\" followed by \"%s\" on UTF-8", bytes, next);
          }
          mrbbc_raise("Encoding::InvalidByteSequenceError", msg);
        }
        buf_put(out, "?", 1);
        i += utf8_subpart(p + i, n - i);
        continue;
      }
      if (!undef) {
        /* CRuby's message: the code point, as U+XXXX (at least four hex digits), and the target's name */
        char msg[96];
        unsigned long cp = utf8_codepoint(p + i, span);
        snprintf(msg, sizeof msg, "U+%04lX from UTF-8 to %s", cp, enc_conv_name(to));
        mrbbc_raise("Encoding::UndefinedConversionError", msg);
      }
      buf_put(out, "?", 1);
      i += span;
      continue;
    }
    if (from == MRBBC_ENC_BINARY) {
      if (!undef) {
        /* the first byte, which has no conversion: to UTF-8 directly, or in the two steps CRuby takes to US-ASCII */
        char msg[160];
        if (to == MRBBC_ENC_UTF8) snprintf(msg, sizeof msg, "\"\\x%02X\" from ASCII-8BIT to UTF-8", (unsigned char)p[i]);
        else snprintf(msg, sizeof msg, "\"\\x%02X\" to UTF-8 in conversion from ASCII-8BIT to UTF-8 to %s",
                      (unsigned char)p[i], enc_conv_name(to));
        mrbbc_raise("Encoding::UndefinedConversionError", msg);
      }
      if (to == MRBBC_ENC_UTF8) buf_put(out, "\xef\xbf\xbd", 3);
      else buf_put(out, "?", 1);
      i++;
      continue;
    }
    /* US-ASCII high byte: invalid, not undefined (CRuby reports the first one, "\xC3" on US-ASCII) */
    if (!inv) {
      char msg[64];
      snprintf(msg, sizeof msg, "\"\\x%02X\" on US-ASCII", c);
      mrbbc_raise("Encoding::InvalidByteSequenceError", msg);
    }
    if (to == MRBBC_ENC_UTF8) buf_put(out, "\xef\xbf\xbd", 3);
    else buf_put(out, "?", 1);
    i++;
  }
}

/* encode(to, **opts) and encode!(to, **opts): the converted copy, or the receiver rewritten in place (encode!). opts may be
 * NULL (no options). */
#ifndef MRBBC_ENC_MRUBY
#define MRBBC_ENC_MRUBY 0
#endif
/* whether a String names an encoding the runtime has (encoding_arg's three and their aliases, any letter case) */
static int enc_name_known(const MV *arg) {
  static const char *const names[] = {"UTF-8", "ASCII-8BIT", "BINARY", "US-ASCII", "ASCII"};
  size_t k;
  long i;
  if (tag_of(arg) != MRBBC_STR) return 1; /* an Encoding object, or encoding_arg's TypeError */
  for (k = 0; k < sizeof names / sizeof names[0]; k++) {
    if ((long)strlen(names[k]) != str_of(arg)->len) continue;
    for (i = 0; i < str_of(arg)->len; i++) {
      char c = str_of(arg)->p[i];
      if ((c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c) != names[k][i]) break;
    }
    if (i == str_of(arg)->len) return 1;
  }
  return 0;
}

void mrbbc_str_encode2(MV *dst, const MV *recv, const MV *to_arg, const MV *from_arg, const MV *opts, int bang) {
  Buf out = BUF_INIT;
  unsigned char from, to;
  int inv, undef;
  if (tag_of(recv) != MRBBC_STR) no_method(bang ? "encode!" : "encode", recv);
  if (bang) check_mutable(recv);
  /* MRBBC_ENC_MRUBY: mruby has no transcoder, so an encoding it lacks (Shift_JIS) leaves the bytes as they are */
  if (MRBBC_ENC_MRUBY && ((to_arg != NULL && !enc_name_known(to_arg)) || (from_arg != NULL && !enc_name_known(from_arg)))) {
    *dst = bang ? *recv : new_str_enc(str_of(recv)->enc, str_of(recv)->p, str_of(recv)->len);
    return;
  }
  to = (to_arg == NULL || tag_of(to_arg) == MRBBC_NIL) ? MRBBC_ENC_UTF8 : encoding_arg(to_arg);
  from = (from_arg == NULL || tag_of(from_arg) == MRBBC_NIL) ? str_of(recv)->enc : encoding_arg(from_arg);
  inv = enc_replace_option(opts, "invalid");
  undef = enc_replace_option(opts, "undef");
  str_encode_buf(&out, recv, from, to, inv, undef);
  if (bang) {
    str_store(dst, (MV *)recv, &out, to);
  } else {
    mv_fstore(dst, new_str_value(out.p ? out.p : "", (long)out.n));
    str_of(dst)->enc = to;
  }
  buf_release(&out);
}

void mrbbc_str_encode_opts(MV *dst, const MV *recv, const MV *arg, const MV *opts, int bang) {
  mrbbc_str_encode2(dst, recv, arg, NULL, opts, bang);
}
