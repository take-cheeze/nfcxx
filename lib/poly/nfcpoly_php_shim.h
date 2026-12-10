// The C side of the PHP backend (nfcpoly_php_shim.c): the part of tools/phpfe's runtime (phprt) that nfcpoly needs,
// behind plain C. A PHP exception is a longjmp to the innermost handler of phprt_try_push, so every call into PHP code
// that can throw is made here, inside a handler of the shim's own, and every throw towards the script (a host function's
// error) is made here too, after the C++ code has returned: a longjmp never crosses a C++ frame (docs/notes/poly.md, "PHP").
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PV PV;  // phprt.h: 16 bytes, the tag at offset 0, the payload at offset 8

enum { NFC_PHP_NIL, NFC_PHP_BOOL, NFC_PHP_INT, NFC_PHP_FLOAT, NFC_PHP_STR, NFC_PHP_ARRAY, NFC_PHP_OBJECT, NFC_PHP_OTHER };

// What a host function, method or accessor is called through: ID is the number its trampoline was made for, SELF the
// object of a method (NULL for a function). Returns 0 with *RET the result, or 1 with *RET a Throwable to throw. Must
// not throw or longjmp.
typedef int (*nfc_php_host_fn)(void* user, long id, PV* args, int nargs, void* self, PV* ret);

// The runtime is started once per process; open makes a world for one context (-1: one is open) and close forgets
// what was declared in it (phprt_world_reset).
int nfc_php_open(nfc_php_host_fn fn, void* user);
void nfc_php_close(void);
long nfc_php_max_trampolines(void);

// PVs the C++ side holds: a value cell of 16 bytes, allocated here (never freed by the runtime, which frees nothing).
PV* nfc_php_cell(void);
void nfc_php_cell_free(PV* c);
void nfc_php_copy(PV* dst, const PV* src);  // phprt_copy: an array gains a reference (copy on write)

int nfc_php_kind(const PV* v);
int nfc_php_bool(const PV* v);
long long nfc_php_int(const PV* v);
double nfc_php_float(const PV* v);
const char* nfc_php_str_data(const PV* v);
size_t nfc_php_str_len(const PV* v);
void nfc_php_set_nil(PV* v);
void nfc_php_set_bool(PV* v, int b);
void nfc_php_set_int(PV* v, long long i);
void nfc_php_set_float(PV* v, double d);
void nfc_php_set_str(PV* v, const char* s, size_t n);
void nfc_php_new_array(PV* v);
void nfc_php_array_push(PV* arr, const PV* elt);
long long nfc_php_array_len(const PV* arr);
int nfc_php_array_is_list(const PV* arr);  // the keys are 0..n-1 in order
void nfc_php_array_set(PV* arr, const char* key, size_t n, const PV* elt);  // ARR[KEY] = ELT (a string key)
void nfc_php_array_key(const PV* arr, long long i, PV* out);  // the I-th key (in order): an int or a string
void nfc_php_array_at(const PV* arr, long long i, PV* out);  // the I-th entry (in order)
void* nfc_php_obj(const PV* v);           // the PObj of an object value
void nfc_php_set_obj(PV* v, void* obj);
const char* nfc_php_class_name_of(const PV* v);  // the class of an object

// Each returns 0 with *OUT the result, or 2 with *OUT the exception thrown.
int nfc_php_run_file(const char* path, void* fn, PV* out);  // registers FN as PATH and runs it in the global scope
int nfc_php_call(const PV* callable, const PV* args, int nargs, PV* out);
int nfc_php_call_method(const PV* obj, const char* name, const PV* args, int nargs, PV* out);
int nfc_php_call_named(const char* fn, const PV* args, int nargs, PV* out);  // a function by name (a builtin too)
int nfc_php_new(const char* cls, const PV* args, int nargs, PV* out);

// Declarations: a host function NAME calling trampoline ID; a host class (NULL when NAME is taken), its methods (each
// on trampoline ID), its end; an object of the class made without its constructor. Return 0, or 2 with *EXC as above.
int nfc_php_def_fn(const char* name, long id, PV* exc);
void* nfc_php_class_begin(const char* name, const char* parent);
void nfc_php_class_method(void* cls, const char* name, long id, int is_static);
void nfc_php_class_end(void* cls);
void nfc_php_new_bare(void* cls, PV* out);
void nfc_php_set_global(const char* name, const PV* v);

void nfc_php_flush(void);  // the output written so far (echo) reaches stdout

#ifdef __cplusplus
}
#endif
