/* CRuby's ruby/st.h: the types of the st_table API (st_data_t, st_index_t, the st_retval codes and the callback types) that an
 * extension names. The table functions are not here: an extension that calls one fails to link (nothing is approximated). */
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
#ifdef __cplusplus
}
#endif
#endif
