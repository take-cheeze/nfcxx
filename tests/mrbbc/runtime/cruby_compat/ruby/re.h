/* CRuby's ruby/re.h over the mrbbc runtime: Regexp and MatchData through their Ruby methods. There is no struct re_registers
 * (an Onigmo region): code that reads a match's registers does not compile. */
#ifndef NFCX_CRUBY_RE_H
#define NFCX_CRUBY_RE_H
#include "ruby.h"
#ifdef __cplusplus
extern "C" {
#endif
VALUE rb_reg_new_str(VALUE src, int opts);
VALUE rb_reg_new(const char *src, long len, int opts);
VALUE rb_reg_regcomp(VALUE str);
VALUE rb_reg_match(VALUE re, VALUE str);
VALUE rb_reg_match2(VALUE re);
VALUE rb_reg_nth_match(int nth, VALUE match);
VALUE rb_reg_last_match(VALUE match);
VALUE rb_reg_match_pre(VALUE match);
VALUE rb_reg_match_post(VALUE match);
VALUE rb_reg_quote(VALUE str);
int rb_reg_options(VALUE re);
VALUE rb_backref_get(void);
void rb_backref_set(VALUE match);
#define RUBY_RE_IGNORECASE 1
#define RUBY_RE_EXTENDED 2
#define RUBY_RE_MULTILINE 4
#ifdef __cplusplus
}
#endif
#endif
