/* CRuby's ruby/st.h: the st_table API that an extension names: its types (st_data_t, st_index_t, the st_retval codes and the
 * callback types), the hash type of a table and the functions. The layer implements them in cruby_rt.c as CRuby's do: a
 * table keeps its entries in insertion order, and a numtable compares keys as integers, a strtable as C strings. The
 * entries are malloc'd and are not collector roots: a table's VALUEs are kept alive by the extension (a registered
 * address or a mark object). */
#ifndef NFCX_CRUBY_ST_H
#define NFCX_CRUBY_ST_H
#include "ruby.h" /* guarded: when ruby.h includes this file, the declarations below follow its own */
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef uintptr_t st_data_t;
typedef st_data_t st_index_t;
typedef struct st_table st_table;
enum st_retval {ST_CONTINUE, ST_STOP, ST_DELETE, ST_CHECK, ST_REPLACE};
typedef int st_compare_func(st_data_t, st_data_t);
typedef st_index_t st_hash_func(st_data_t);
typedef int st_update_callback_func(st_data_t *key, st_data_t *value, st_data_t arg, int existing);
typedef int st_foreach_callback_func(st_data_t, st_data_t, st_data_t);
typedef int st_foreach_check_callback_func(st_data_t, st_data_t, st_data_t, int);
struct st_hash_type {
  int (*compare)(st_data_t, st_data_t); /* 0 when the keys are equal */
  st_index_t (*hash)(st_data_t);
};
st_table *st_init_table(const struct st_hash_type *);
st_table *st_init_table_with_size(const struct st_hash_type *, st_index_t);
st_table *st_init_numtable(void);
st_table *st_init_numtable_with_size(st_index_t);
st_table *st_init_strtable(void);
st_table *st_init_strtable_with_size(st_index_t);
int st_delete(st_table *, st_data_t *, st_data_t *);
int st_insert(st_table *, st_data_t, st_data_t);
void st_add_direct(st_table *, st_data_t, st_data_t);
int st_lookup(st_table *, st_data_t, st_data_t *);
int st_foreach(st_table *, st_foreach_callback_func *, st_data_t);
void st_clear(st_table *);
void st_free_table(st_table *);
/* ASCII case only, whatever the locale (CRuby's st_locale_insensitive_strcasecmp) */
int st_strcasecmp(const char *s1, const char *s2);
int st_strncasecmp(const char *s1, const char *s2, size_t n);
#ifdef __cplusplus
}
#endif
#endif
