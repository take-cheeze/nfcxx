/* CRuby's ruby/re.h over the mrbbc runtime: Regexp and MatchData through their Ruby methods. A match's registers are
 * Onigmo's struct re_registers (the runtime's Onigmo, onigmo.h, built with the same headers as CRuby's), and a Regexp's
 * compiled pattern is a regex_t the layer compiles from the source once (RREGEXP_PTR, rb_reg_onig_match). The struct
 * RRegexp of CRuby (its usecnt) is not here: code that uses it needs HAVE_RB_REG_ONIG_MATCH to avoid it. */
#ifndef NFCX_CRUBY_RE_H
#define NFCX_CRUBY_RE_H
#include "ruby.h"
/* the layer's Onigmo library is built without RUBY, so its struct re_registers has the capture history field: the headers
 * must say the same (CRuby's own Onigmo, built with RUBY, has no such field; an extension sees only the registers' bounds) */
#ifndef USE_CAPTURE_HISTORY
# define USE_CAPTURE_HISTORY
#endif
#include <naraku_onigmo.h>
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

/* The compiled pattern of a Regexp (kept by the layer for the program's life, one per source and options) and the
 * match of str by it: the match function gets the pattern, the registers are regs (CRuby's rb_reg_onig_match). */
regex_t *RREGEXP_PTR(VALUE re);
OnigPosition rb_reg_onig_match(VALUE re, VALUE str,
                               OnigPosition (*match)(regex_t *reg, VALUE str, struct re_registers *regs, void *args),
                               void *args, struct re_registers *regs);
int rb_reg_region_copy(struct re_registers *to, const struct re_registers *from);
/* a match is busy while C code reads its registers; the layer's matches are copies, so there is nothing to hold */
void rb_match_busy(VALUE match);

#define RUBY_RE_IGNORECASE 1
#define RUBY_RE_EXTENDED 2
#define RUBY_RE_MULTILINE 4
#ifdef __cplusplus
}
#endif
#endif
