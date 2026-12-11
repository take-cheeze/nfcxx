/* A CRuby C extension in the shape of the date extension's parser: date_parse.c's subx, parse_eu_cb and mon_num, then the
 * month's number as s3e makes it: an Integer's to_s, the digits copied into an ALLOCV buffer, and rb_cstr_to_inum. run.sh
 * builds it with CRuby's mkmf and against the layer; app.rb must print the same under both, also under MRBBC_GC_THRESHOLD=1. */
#include "ruby.h"
#include "ruby/re.h"
#include <ctype.h>
#include <strings.h>

static VALUE mRm;

static const char abbr_months[][4] = {
    "jan", "feb", "mar", "apr", "may", "jun",
    "jul", "aug", "sep", "oct", "nov", "dec"
};

static int mon_num(VALUE s) {
  int i;
  for (i = 0; i < (int)(sizeof abbr_months / sizeof abbr_months[0]); i++)
    if (strncasecmp(abbr_months[i], RSTRING_PTR(s), 3) == 0) break;
  return i + 1;
}

/* the digits of m (a String) as s3e copies them into a buffer and reads them as an Integer */
static VALUE rm_digits_num(VALUE m) {
  VALUE vbuf = 0;
  const char *s = RSTRING_PTR(m), *ep = RSTRING_END(m), *bp;
  while (s < ep && !isdigit((unsigned char)*s)) s++;
  bp = s;
  while (s < ep && isdigit((unsigned char)*s)) s++;
  char *buf = ALLOCV_N(char, vbuf, s - bp + 1);
  memcpy(buf, bp, s - bp);
  buf[s - bp] = '\0';
  VALUE im = rb_cstr_to_inum(buf, 10, 0);
  ALLOCV_END(vbuf);
  return im;
}

/* date's parse_eu_cb: the groups of m, the month read after the other groups are fetched, then as an Integer */
static VALUE rm_eu_cb(VALUE m, VALUE be, VALUE en) {
  VALUE y, mon, d, b;
  d = rb_reg_nth_match(1, m);
  mon = rb_reg_nth_match(2, m);
  b = rb_reg_nth_match(3, m);
  y = rb_reg_nth_match(4, m);
  int mn = mon_num(mon);
  VALUE mstr = rb_funcall(INT2FIX(mn), rb_intern("to_s"), 0);
  VALUE mnum = rm_digits_num(mstr);
  return rb_ary_new_from_args(7, d, INT2FIX(mn), NIL_P(b) ? Qnil : b, y, be, en, mnum);
}

/* a temporary String whose only reference is the pointer taken from it (the owner is dead): its bytes are copied into an
 * ALLOCV buffer, which is allocated before the copy. CRuby keeps a small buffer on the stack, so no collection runs there. */
static char digits[4096];  /* the digits 0..9 repeated (set by Init_regmatch): a String of n bytes is digits[0, n) */
static VALUE rm_alloc_dead(VALUE self, VALUE n) {
  long len = NUM2LONG(n);
  VALUE vbuf = 0;
  const char *p = RSTRING_PTR(rb_str_new(digits, len));
  char *buf = ALLOCV_N(char, vbuf, len);
  memcpy(buf, p, (size_t)len);
  VALUE out = rb_str_new(buf, len);
  ALLOCV_END(vbuf);
  return out;
}

/* date's subx: the match is taken, then the callback */
static VALUE rm_subx(VALUE self, VALUE str, VALUE pat) {
  VALUE m = rb_funcall(pat, rb_intern("match"), 1, str);
  if (NIL_P(m)) return Qnil;
  VALUE be = rb_funcall(m, rb_intern("begin"), 1, INT2FIX(0));
  VALUE en = rb_funcall(m, rb_intern("end"), 1, INT2FIX(0));
  return rm_eu_cb(m, be, en);
}

void Init_regmatch(void) {
  for (int i = 0; i < (int)sizeof digits; i++) digits[i] = (char)('0' + i % 10);
  mRm = rb_define_module("Rm");
  rb_define_module_function(mRm, "subx", rm_subx, 2);
  rb_define_module_function(mRm, "alloc_dead", rm_alloc_dead, 1);
}
