/* Harness for the converted api_enc_coderange gem (nfcx_enc.h): runs the gem's Ruby-level methods on byte strings in each of
 * the fork's three encodings, against the expected coderange. Built with -DGEM_INIT=<the gem's init function> and linked with
 * libmruby.a (run.sh). Exit 0 when every case agrees. */
#include <stdio.h>
#include <string.h>
#include <mruby.h>
#include <mruby/string.h>
#include <mruby/encoding.h>

void GEM_INIT(mrb_state *mrb);

static int failures = 0;

static void expect_broken(mrb_state *mrb, mrb_value mod, const char *label, const char *bytes, size_t n, int idx, int want)
{
  mrb_value s = mrb_str_new(mrb, bytes, (mrb_int)n);
  mrb_value r;
  s = rb_enc_associate_index(s, idx);
  r = mrb_funcall(mrb, mod, "broken?", 1, s);
  if (mrb_bool(r) != (want != 0)) {
    printf("FAIL %s: broken? = %s, want %s\n", label, mrb_bool(r) ? "true" : "false", want ? "true" : "false");
    failures++;
  }
}

int main(void)
{
  mrb_state *mrb = mrb_open();
  mrb_value mod, name;
  if (!mrb) return 1;
  GEM_INIT(mrb);
  mod = mrb_obj_value(mrb_module_get(mrb, "EncCoderange"));

  expect_broken(mrb, mod, "ascii utf-8", "abc", 3, ENCINDEX_UTF_8, 0);
  expect_broken(mrb, mod, "two-byte utf-8", "\xc3\xa9", 2, ENCINDEX_UTF_8, 0);
  expect_broken(mrb, mod, "four-byte utf-8", "\xf0\x9f\x98\x80", 4, ENCINDEX_UTF_8, 0);
  expect_broken(mrb, mod, "lone continuation", "\xff", 1, ENCINDEX_UTF_8, 1);
  expect_broken(mrb, mod, "overlong C0", "\xc0\xaf", 2, ENCINDEX_UTF_8, 1);
  expect_broken(mrb, mod, "surrogate ED A0", "\xed\xa0\x80", 3, ENCINDEX_UTF_8, 1);
  expect_broken(mrb, mod, "truncated three-byte", "\xe3\x81", 2, ENCINDEX_UTF_8, 1);
  expect_broken(mrb, mod, "above U+10FFFF", "\xf4\x90\x80\x80", 4, ENCINDEX_UTF_8, 1);
  expect_broken(mrb, mod, "binary high byte", "\xff", 1, ENCINDEX_ASCII_8BIT, 0);
  expect_broken(mrb, mod, "us-ascii high byte", "\xff", 1, ENCINDEX_US_ASCII, 1);
  expect_broken(mrb, mod, "us-ascii plain", "abc", 3, ENCINDEX_US_ASCII, 0);

  name = mrb_funcall(mrb, mod, "name", 1, rb_enc_associate_index(mrb_str_new_cstr(mrb, "x"), ENCINDEX_ASCII_8BIT));
  if (strcmp(mrb_string_value_cstr(mrb, &name), "ASCII-8BIT") != 0) {
    printf("FAIL rb_enc_name of ASCII-8BIT: %s\n", mrb_string_value_cstr(mrb, &name));
    failures++;
  }
  mrb_close(mrb);
  if (failures) { printf("%d failure(s)\n", failures); return 1; }
  printf("enc coderange: OK\n");
  return 0;
}
