/* ruby/encoding.h over the mrbbc runtime: a String carries one of the runtime's three encodings (UTF-8, ASCII-8BIT and
 * US-ASCII; mrbrt_internal.h's MRBBC_ENC_*). An rb_encoding is one of three static descriptors, and an encoding index is
 * CRuby's index of that encoding (ASCII-8BIT 0, UTF-8 1, US-ASCII 2). Another encoding is ArgumentError where it is asked for. */
#ifndef NFCX_CRUBY_ENCODING_H
#define NFCX_CRUBY_ENCODING_H
#include "ruby.h"
/* Onigmo's types (OnigUChar, OnigCodePoint, ...) are the runtime's own; an rb_encoding is the layer's descriptor below, not
 * Onigmo's OnigEncodingType (extensions use an encoding through the rb_enc_* functions and macros, not the ONIGENC_ ones) */
/* the layer's Onigmo library is built without RUBY, so its struct re_registers has the capture history field: the headers
 * must say the same (CRuby's own Onigmo, built with RUBY, has no such field; an extension sees only the registers' bounds) */
#ifndef USE_CAPTURE_HISTORY
# define USE_CAPTURE_HISTORY
#endif
#include <naraku_onigmo.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct rb_cx_encoding {
  const char *name;
  int index;    /* CRuby's index */
  int min_len;  /* the shortest character, in bytes */
  int max_len;  /* the longest */
} rb_encoding;

#define RUBY_ENCINDEX_ASCII_8BIT 0
#define RUBY_ENCINDEX_UTF_8 1
#define RUBY_ENCINDEX_US_ASCII 2
#define RUBY_ENCINDEX_BUILTIN_MAX 3
#define ENCINDEX_ASCII_8BIT RUBY_ENCINDEX_ASCII_8BIT
#define ENCINDEX_UTF_8 RUBY_ENCINDEX_UTF_8
#define ENCINDEX_US_ASCII RUBY_ENCINDEX_US_ASCII

rb_encoding *rb_utf8_encoding(void);
rb_encoding *rb_ascii8bit_encoding(void);
rb_encoding *rb_usascii_encoding(void);
rb_encoding *rb_default_external_encoding(void);
rb_encoding *rb_default_internal_encoding(void);
rb_encoding *rb_locale_encoding(void);
rb_encoding *rb_filesystem_encoding(void);
int rb_utf8_encindex(void);
int rb_locale_encindex(void);
#define ENCODING_INLINE_MAX 127
#define ENCODING_SET_INLINED(obj, i) rb_enc_set_index((obj), (i))
VALUE rb_check_symbol_cstr(const char *ptr, long len, rb_encoding *enc);
int rb_ascii8bit_encindex(void);
int rb_usascii_encindex(void);
rb_encoding *rb_enc_from_index(int idx);
int rb_enc_to_index(rb_encoding *enc);
int rb_enc_find_index(const char *name);
rb_encoding *rb_enc_find(const char *name);
rb_encoding *rb_to_encoding(VALUE enc);
int rb_to_encoding_index(VALUE enc);
VALUE rb_enc_from_encoding(rb_encoding *enc);
rb_encoding *rb_enc_get(VALUE obj);
VALUE rb_obj_encoding(VALUE obj);
VALUE rb_enc_interned_str(const char *ptr, long len, rb_encoding *enc);
VALUE rb_enc_interned_str_cstr(const char *ptr, rb_encoding *enc);
VALUE rb_str_encode(VALUE str, VALUE to, int ecflags, VALUE ecopts);
int rb_enc_get_index(VALUE obj);
VALUE rb_enc_associate(VALUE obj, rb_encoding *enc);
VALUE rb_enc_associate_index(VALUE obj, int idx);
void rb_enc_set_index(VALUE obj, int idx);
void rb_enc_copy(VALUE dst, VALUE src);
rb_encoding *rb_enc_check(VALUE a, VALUE b);
rb_encoding *rb_enc_compatible(VALUE a, VALUE b);
VALUE rb_enc_str_new(const char *ptr, long len, rb_encoding *enc);
VALUE rb_enc_str_new_cstr(const char *ptr, rb_encoding *enc);
VALUE rb_enc_str_new_static(const char *ptr, long len, rb_encoding *enc);
VALUE rb_enc_str_buf_cat(VALUE str, const char *ptr, long len, rb_encoding *enc);
VALUE rb_external_str_new_with_enc(const char *ptr, long len, rb_encoding *enc);
VALUE rb_str_export_to_enc(VALUE str, rb_encoding *enc);
VALUE rb_str_conv_enc(VALUE str, rb_encoding *from, rb_encoding *to);
/* transcoding (econv) is not supported: the encodings here are UTF-8, ASCII-8BIT and US-ASCII, and nothing converts between them.
 * zlib's GzipReader names these for its encoding options; each raises NotImplementedError when it runs */
typedef struct rb_econv_t rb_econv_t;
enum { ECONV_PARTIAL_INPUT = 0x00010000, ECONV_AFTER_OUTPUT = 0x00020000 };
typedef enum {
  econv_invalid_byte_sequence, econv_undefined_conversion, econv_destination_buffer_full, econv_source_buffer_empty,
  econv_finished, econv_after_output, econv_incomplete_input
} rb_econv_result_t;
rb_econv_t *rb_econv_open_opts(const char *source_encoding, const char *destination_encoding, int ecflags, VALUE ecopts);
int rb_econv_prepare_opts(VALUE opthash, VALUE *ecopts);
VALUE rb_econv_str_convert(rb_econv_t *ec, VALUE src, int flags);
rb_econv_result_t rb_econv_convert(rb_econv_t *ec, const unsigned char **source_buffer_ptr, const unsigned char *source_buffer_end,
                                   unsigned char **destination_buffer_ptr, unsigned char *destination_buffer_end, int flags);
void rb_econv_close(rb_econv_t *ec);
void rb_econv_check_error(rb_econv_t *ec);
VALUE rb_str_conv_enc_opts(VALUE str, rb_encoding *from, rb_encoding *to, int ecflags, VALUE ecopts);
int rb_io_extract_encoding_option(VALUE opt, rb_encoding **enc_p, rb_encoding **enc2_p, int *fmode_p);
VALUE rb_str_encode(VALUE str, VALUE to, int ecflags, VALUE ecopts);
VALUE rb_enc_sprintf(rb_encoding *enc, const char *fmt, ...);
void rb_enc_raise(rb_encoding *enc, VALUE exc, const char *fmt, ...) __attribute__((noreturn));
VALUE rb_enc_uint_chr(unsigned int code, rb_encoding *enc);
int rb_enc_str_asciionly_p(VALUE str);
int rb_enc_str_asciicompat_p(VALUE str);
int rb_enc_asciicompat(rb_encoding *enc);
int rb_enc_str_coderange(VALUE str);
long rb_enc_strlen(const char *p, const char *e, rb_encoding *enc);
long rb_memsearch(const void *x, long m, const void *y, long n, rb_encoding *enc);
long rb_str_coderange_scan_restartable(const char *s, const char *e, rb_encoding *enc, int *cr);
int rb_enc_mbclen(const char *p, const char *e, rb_encoding *enc);
int rb_enc_precise_mbclen(const char *p, const char *e, rb_encoding *enc);
int rb_enc_codelen(int code, rb_encoding *enc);
unsigned int rb_enc_codepoint_len(const char *p, const char *e, int *len, rb_encoding *enc);
int rb_enc_codepoint(const char *p, const char *e, rb_encoding *enc);
int rb_enc_mbcput(unsigned int c, void *buf, rb_encoding *enc);
int rb_enc_ascget(const char *p, const char *e, int *len, rb_encoding *enc);
int rb_enc_toupper(int c, rb_encoding *enc);
int rb_enc_tolower(int c, rb_encoding *enc);
int rb_enc_dummy_p(rb_encoding *enc);
#define rb_enc_name(enc) ((enc)->name)
#define rb_enc_mbminlen(enc) ((enc)->min_len)
#define rb_enc_mbmaxlen(enc) ((enc)->max_len)
#define rb_enc_asciicompat_p(enc) rb_enc_asciicompat(enc)
#define rb_enc_isascii(c, enc) ((unsigned)(c) < 128)
#define rb_enc_isspace(c, enc) (rb_enc_isascii(c, enc) && rb_isspace(c))
#define rb_enc_isdigit(c, enc) (rb_enc_isascii(c, enc) && ISDIGIT(c))
#define rb_enc_isalpha(c, enc) (rb_enc_isascii(c, enc) && ISALPHA(c))
#define rb_enc_isalnum(c, enc) (rb_enc_isascii(c, enc) && ISALNUM(c))
#define rb_enc_isprint(c, enc) (rb_enc_isascii(c, enc) && ISPRINT(c))
#define rb_enc_isupper(c, enc) (rb_enc_isascii(c, enc) && ISUPPER(c))
#define rb_enc_islower(c, enc) (rb_enc_isascii(c, enc) && ISLOWER(c))
#define rb_enc_left_char_head(s, p, e, enc) rb_cx_enc_left_char_head((s), (p), (e), (enc))
char *rb_cx_enc_left_char_head(const char *s, const char *p, const char *e, rb_encoding *enc);
#define ENC_CODERANGE_UNKNOWN 0
#define ENC_CODERANGE_7BIT 0x100000
#define ENC_CODERANGE_VALID 0x200000
#define ENC_CODERANGE_BROKEN 0x300000
#define RUBY_ENC_CODERANGE_UNKNOWN ENC_CODERANGE_UNKNOWN
#define RUBY_ENC_CODERANGE_7BIT ENC_CODERANGE_7BIT
#define RUBY_ENC_CODERANGE_VALID ENC_CODERANGE_VALID
#define RUBY_ENC_CODERANGE_BROKEN ENC_CODERANGE_BROKEN
#define ENC_CODERANGE(obj) rb_enc_str_coderange(obj)
#define RB_ENC_CODERANGE(obj) ENC_CODERANGE(obj)
#define ENC_CODERANGE_7BIT_P(cr) ((cr) == ENC_CODERANGE_7BIT)
#define ENC_CODERANGE_ASCIIONLY(obj) (ENC_CODERANGE(obj) == ENC_CODERANGE_7BIT)
#define ENC_CODERANGE_CLEAN_P(cr) ((cr) == ENC_CODERANGE_7BIT || (cr) == ENC_CODERANGE_VALID)
#define RB_ENC_CODERANGE_CLEAN_P(cr) ENC_CODERANGE_CLEAN_P(cr)
#define ENC_CODERANGE_AND(a, b) ((a) == ENC_CODERANGE_7BIT ? (b) : (a) != ENC_CODERANGE_VALID ? ENC_CODERANGE_UNKNOWN : (b) == ENC_CODERANGE_7BIT ? ENC_CODERANGE_VALID : (b))
#define ENC_CODERANGE_SET_IF_KNOWN(obj, cr) ((void)(obj), (void)(cr))
#define ENC_CODERANGE_CLEAR(obj) ((void)(obj))
#define ENC_CODERANGE_SET(obj, cr) ((void)(obj), (void)(cr))
#define ENCODING_GET(obj) rb_enc_get_index(obj)
#define RB_ENCODING_GET(obj) rb_enc_get_index(obj)
#define RB_ENCODING_GET_INLINED(obj) rb_enc_get_index(obj)
void rb_enc_raise(rb_encoding *enc, VALUE exc, const char *fmt, ...);
#define ENCODING_SET(obj, i) rb_enc_set_index((obj), (i))
#define ENCODING_GET_INLINED(obj) rb_enc_get_index(obj)
#define RB_ENCODING_GET(obj) rb_enc_get_index(obj)
#define RB_ENCODING_GET_INLINED(obj) rb_enc_get_index(obj)
#define ENCODING_IS_ASCII8BIT(obj) (rb_enc_get_index(obj) == RUBY_ENCINDEX_ASCII_8BIT)
#define MBCLEN_CHARFOUND_P(ret) ((ret) > 0)
#define MBCLEN_CHARFOUND_LEN(ret) (ret)
#define MBCLEN_INVALID_P(ret) ((ret) == -1)
#define MBCLEN_NEEDMORE_P(ret) ((ret) < -1)
#define MBCLEN_NEEDMORE_LEN(ret) (-1 - (ret))
#define ONIGENC_CONSTRUCT_MBCLEN_CHARFOUND(n) (n)
#define ONIGENC_CONSTRUCT_MBCLEN_INVALID() (-1)
#define ECONV_INVALID_REPLACE 0x2
#define ECONV_UNDEF_REPLACE 0x20
extern VALUE rb_cEncoding;

#ifdef __cplusplus
}
#endif

#endif
