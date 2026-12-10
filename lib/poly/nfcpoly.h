/* nfcpoly's C API: evaluate scripts of other languages from C (or Rust, or anything with a C FFI) and share
 * functions and objects with them. A layer over the C++ API of nfcpoly.hpp; see docs/notes/poly.md, "The C API".
 *
 *   nfcpoly_context* ctx = nfcpoly_context_new();
 *   nfcpoly_bind_fn(ctx, "scale", 1, 1, scale_cb, NULL, NULL);
 *   nfcpoly_value* v = NULL;
 *   if (nfcpoly_eval(ctx, "ast", "return scale(21)", -1, &v) == NFCPOLY_OK) {
 *     int64_t n;
 *     nfcpoly_value_as_int(v, &n);
 *     nfcpoly_value_free(v);
 *   } else {
 *     fprintf(stderr, "%s: %s\n", nfcpoly_error_class(), nfcpoly_error_message());
 *   }
 *   nfcpoly_context_free(ctx);
 *
 * Link nfcpoly.cpp, nfcpoly_c.cpp and the backends of the languages wanted (the table of poly.md); the program is linked
 * by a C++ driver (nfcxx), whatever the language of its main.
 *
 * Conventions:
 *   - Every function that can fail returns an nfcpoly_status. On failure the calling thread's last error is set
 *     (nfcpoly_error_*); on success it is left alone. Output parameters are written only on success.
 *   - An nfcpoly_value* returned to the caller is owned by the caller and freed with nfcpoly_value_free. Values passed in
 *     (arguments, a value to bind) are borrowed: the callee copies what it keeps.
 *   - Strings are byte strings with an explicit length; a length of -1 means "up to the NUL".
 *   - A pointer to a string or a value that a function returns as borrowed stays valid as long as the value it was read
 *     from is not freed or read again with a function that says it overwrites it.
 *   - No C++ exception leaves these functions.
 * Not thread safe: one context per thread, like the C++ API.
 */
#ifndef NFCPOLY_H
#define NFCPOLY_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum nfcpoly_status {
  NFCPOLY_OK = 0,
  NFCPOLY_ERR_UNSUPPORTED = 1, /* no backend for the language is linked in */
  NFCPOLY_ERR_SYNTAX = 2,      /* the source did not parse */
  NFCPOLY_ERR_SCRIPT = 3,      /* a script error nothing rescued; nfcpoly_error_class names its class */
  NFCPOLY_ERR_CONVERSION = 4,  /* a value is not of the kind asked for, or out of range */
  NFCPOLY_ERR_HOST = 5,        /* an error raised by a bound function (nfcpoly_raise, or a C++ exception) */
  NFCPOLY_ERR_ARGUMENT = 6,    /* a bad argument to this API: a null pointer, an invalid name, an index out of range */
  NFCPOLY_ERR_OTHER = 7        /* anything else the library reports (a value whose context is gone, ...) */
} nfcpoly_status;

typedef enum nfcpoly_kind {
  NFCPOLY_NIL = 0,
  NFCPOLY_BOOL = 1,
  NFCPOLY_INT = 2,
  NFCPOLY_FLOAT = 3,
  NFCPOLY_STRING = 4,
  NFCPOLY_ARRAY = 5,   /* an array made in C, or a script array (a Ruby Array, a Lua sequence, a Python list, ...) */
  NFCPOLY_OBJECT = 6,  /* an object of a class registered with nfcpoly_def_class (or the C++ API) */
  NFCPOLY_SCRIPT = 7   /* any other script value (a function, a hash, a script object), held in its interpreter */
} nfcpoly_kind;

typedef struct nfcpoly_context nfcpoly_context;
typedef struct nfcpoly_value nfcpoly_value;
typedef struct nfcpoly_class nfcpoly_class;

/* ---- errors (per thread) ---------------------------------------------------------------------------------------- */
nfcpoly_status nfcpoly_error_status(void);
/* The script's class of the error ("ZeroDivisionError", "TypeError", "LuaError"), "SyntaxError", the class given to
   nfcpoly_raise, or the library's own name of the error ("ConversionError", "ArgumentError", ...). Never NULL. */
const char* nfcpoly_error_class(void);
const char* nfcpoly_error_message(void);
size_t nfcpoly_error_backtrace_len(void);
const char* nfcpoly_error_backtrace_at(size_t i); /* NULL past the end */
void nfcpoly_error_clear(void);

/* ---- languages and contexts ------------------------------------------------------------------------------------- */
/* The languages linked into the program, sorted ("ast", "js", "lua", "php", "python", "ruby", ...): i from 0; NULL past
   the end. The names are static. */
const char* nfcpoly_language(size_t i);

nfcpoly_context* nfcpoly_context_new(void); /* NULL only when out of memory */
/* Closes the interpreters. Values that outlive their context stay valid to free and to read as plain data. */
void nfcpoly_context_free(nfcpoly_context* ctx);

/* Runs CODE (LEN bytes, or up to the NUL when LEN is -1) in LANGUAGE. *OUT (may be NULL to drop it) is the result:
   Ruby's last expression, Lua's (and ast's) returned value, Python's last expression statement, ... (poly.md). */
nfcpoly_status nfcpoly_eval(nfcpoly_context* ctx, const char* language, const char* code, ptrdiff_t len,
                            nfcpoly_value** out);

/* ---- values ----------------------------------------------------------------------------------------------------- */
nfcpoly_value* nfcpoly_value_nil(void);
nfcpoly_value* nfcpoly_value_bool(int b);
nfcpoly_value* nfcpoly_value_int(int64_t i);
nfcpoly_value* nfcpoly_value_float(double d);
nfcpoly_value* nfcpoly_value_string(const char* s, ptrdiff_t len);
/* An array of copies of the N values ITEMS (borrowed). */
nfcpoly_value* nfcpoly_value_array(const nfcpoly_value* const* items, size_t n);
nfcpoly_value* nfcpoly_value_copy(const nfcpoly_value* v); /* another reference to the same value */
void nfcpoly_value_free(nfcpoly_value* v);                 /* NULL is fine */

nfcpoly_kind nfcpoly_value_kind(const nfcpoly_value* v);
nfcpoly_status nfcpoly_value_as_bool(const nfcpoly_value* v, int* out);
nfcpoly_status nfcpoly_value_as_int(const nfcpoly_value* v, int64_t* out);    /* a whole float converts */
nfcpoly_status nfcpoly_value_as_float(const nfcpoly_value* v, double* out);   /* an integer converts */
/* The bytes of a string value (not NUL-terminated in general, though a NUL follows them). Borrowed from V. */
nfcpoly_status nfcpoly_value_as_string(nfcpoly_value* v, const char** ptr, size_t* len);
/* An array's length, and a new value for its element I (a script array is copied out of its interpreter once). */
nfcpoly_status nfcpoly_value_array_len(nfcpoly_value* v, size_t* out);
nfcpoly_status nfcpoly_value_array_get(nfcpoly_value* v, size_t i, nfcpoly_value** out);
/* The script's own text for the value (Ruby's inspect, Python's repr, ...), and the script's name of its type. Borrowed
   from V; each call overwrites the text of the previous one on the same value. */
const char* nfcpoly_value_inspect(nfcpoly_value* v);
const char* nfcpoly_value_class_name(nfcpoly_value* v);

/* V.METHOD(ARGS...) in V's language, and V(ARGS...) (a Ruby Proc, a Lua function, a Python callable, ...). *OUT may be
   NULL. */
nfcpoly_status nfcpoly_value_call(const nfcpoly_value* v, const char* method, const nfcpoly_value* const* args,
                                  size_t nargs, nfcpoly_value** out);
nfcpoly_status nfcpoly_value_execute(const nfcpoly_value* v, const nfcpoly_value* const* args, size_t nargs,
                                     nfcpoly_value** out);

/* ---- sharing with scripts --------------------------------------------------------------------------------------- */
/* A bound function. ARGS are borrowed for the call. Return NFCPOLY_OK and set *RESULT to a new value (or leave it NULL for
   nil); or return an error: the status of a failed call into this API made in the callback (its error is raised in the
   script: a script error as the very script error object, a conversion as a TypeError), or the status nfcpoly_raise
   returned. */
typedef nfcpoly_status (*nfcpoly_fn)(void* userdata, const nfcpoly_value* const* args, size_t nargs,
                                     nfcpoly_value** result);
/* A method of a registered class: SELF is the C object. */
typedef nfcpoly_status (*nfcpoly_method)(void* userdata, void* self, const nfcpoly_value* const* args, size_t nargs,
                                         nfcpoly_value** result);
/* A constructor: sets *OBJ to a new C object, which the script then owns (the class's destroy frees it). */
typedef nfcpoly_status (*nfcpoly_ctor)(void* userdata, const nfcpoly_value* const* args, size_t nargs, void** obj);

/* Records an error for a bound function to return: `return nfcpoly_raise("ValueError", "bad input");`. The script sees a
   host error (NfcPoly::HostError in Ruby, HostError in Python, ...) with that message; if nothing rescues it, the eval
   that started the script fails with NFCPOLY_ERR_HOST and this class and message. Returns NFCPOLY_ERR_HOST. */
nfcpoly_status nfcpoly_raise(const char* cls, const char* message);

/* A script can call NAME(args...), with MIN_ARGS..MAX_ARGS arguments (the missing trailing ones arrive as nil).
   FREE_USERDATA (may be NULL) is called with USERDATA when the context is freed. NAME is a lower-case identifier. */
nfcpoly_status nfcpoly_bind_fn(nfcpoly_context* ctx, const char* name, int min_args, int max_args, nfcpoly_fn fn,
                               void* userdata, void (*free_userdata)(void*));
/* A script sees NAME as a global holding a copy of VALUE (borrowed). */
nfcpoly_status nfcpoly_set(nfcpoly_context* ctx, const char* name, const nfcpoly_value* value);
/* A script sees NAME as a variable that is read through GET and written through SET (NULL: read only). */
typedef nfcpoly_status (*nfcpoly_getter)(void* userdata, nfcpoly_value** result);
typedef nfcpoly_status (*nfcpoly_setter)(void* userdata, const nfcpoly_value* value);
nfcpoly_status nfcpoly_bind_variable(nfcpoly_context* ctx, const char* name, nfcpoly_getter get, nfcpoly_setter set,
                                     void* userdata, void (*free_userdata)(void*));

/* A script class NAME (upper-case first) for C objects. DESTROY (may be NULL) frees an object the scripts own (made by
   the constructor, or passed with nfcpoly_value_object(..., 1)) when the last reference to it is gone. The class lives
   as long as the context; *OUT is borrowed from it. */
nfcpoly_status nfcpoly_def_class(nfcpoly_context* ctx, const char* name, void (*destroy)(void*), nfcpoly_class** out);
nfcpoly_status nfcpoly_class_ctor(nfcpoly_class* cls, int min_args, int max_args, nfcpoly_ctor fn, void* userdata);
nfcpoly_status nfcpoly_class_method(nfcpoly_class* cls, const char* name, int min_args, int max_args, nfcpoly_method fn,
                                    void* userdata);
/* obj.NAME reads through GET (a method with no arguments), obj.NAME = v writes through SET (a method with one; may be
   NULL). */
nfcpoly_status nfcpoly_class_property(nfcpoly_class* cls, const char* name, nfcpoly_method get, nfcpoly_method set,
                                      void* userdata);
/* A value for the C object OBJ of class CLS. With OWNED the scripts own it (CLS's destroy frees it); else the caller keeps
   it alive while scripts can reach it. */
nfcpoly_value* nfcpoly_value_object(nfcpoly_class* cls, void* obj, int owned);
/* The C object of V when it is an object of CLS (NULL is nil when ALLOW_NIL). */
nfcpoly_status nfcpoly_value_as_object(const nfcpoly_value* v, nfcpoly_class* cls, int allow_nil, void** out);

#ifdef __cplusplus
}
#endif

#endif /* NFCPOLY_H */
