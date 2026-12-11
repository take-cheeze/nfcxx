/* CRuby's ruby/util.h over the mrbbc runtime: its helpers are declared in ruby.h */
#ifndef NFCX_CRUBY_UTIL_H
#define NFCX_CRUBY_UTIL_H
#include <sys/types.h>
#include "ruby.h"
#define ruby_qsort qsort_r
/* the decimal digits of n bits, an approximation (CRuby's ruby/util.h) */
#define DECIMAL_SIZE_OF_BITS(n) (((n) * 3010 + 9998) / 9999)
#define DECIMAL_SIZE_OF_BYTES(n) DECIMAL_SIZE_OF_BITS((n) * CHAR_BIT)
#define scan_oct(s, l, e) ruby_scan_oct((s), (l), (e))
#define scan_hex(s, l, e) ruby_scan_hex((s), (l), (e))
unsigned long ruby_scan_oct(const char *s, size_t len, size_t *retlen);
extern const char ruby_hexdigits[];
extern const signed char ruby_digit36_to_number_table[];
unsigned long ruby_scan_digits(const char *str, ssize_t len, int base, size_t *retlen, int *overflow);
#endif
