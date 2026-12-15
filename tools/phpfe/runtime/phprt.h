/* The runtime of the PHP front end (tools/phpfe, docs/notes/php-pathb.md): the values the lowered IR computes on, and
 * the helpers it calls. A value is 16 bytes, the IR's (struct "PV"): the type tag at offset 0 (Zend's IS_* numbers) and
 * the payload at offset 8. A boolean is its tag (IS_FALSE, IS_TRUE); an integer is its value; a float is the bits of its
 * double; a string or array is the address of its object. Objects are never freed: an array has a reference count that
 * only grows, which is enough for PHP's copy-on-write value semantics (a shared array is copied before a write). */
#ifndef NFCXX_PHPRT_H
#define NFCXX_PHPRT_H

#define PHPRT_PHP_VERSION "8.3.6" /* the PHP the runtime follows (PHP_VERSION, phpversion()) */
#include <stddef.h>
#include <stdint.h>

typedef struct PV {
  uint32_t tag;
  uint32_t pad;
  int64_t v;
} PV;

/* zend_types.h */
#define PHP_UNDEF 0u
#define PHP_NULL 1u
#define PHP_FALSE 2u
#define PHP_TRUE 3u
#define PHP_LONG 4u
#define PHP_DOUBLE 5u
#define PHP_STRING 6u
#define PHP_ARRAY 7u
#define PHP_OBJECT 8u
/* A resource (fopen's streams, opendir's handles, STDIN/STDOUT/STDERR): the payload is the address of its PRes. */
#define PHP_RESOURCE 9u
/* A PHP reference (`&`): the payload is the address of a shared box (PRef) that holds the value. Every holder of the
 * reference (variables, array elements, a closure's by-reference use, a static or global binding) has this PV; reading
 * one reads the box, writing one writes the box. A temporary of the frame never keeps one past the call it is passed to. */
#define PHP_REFERENCE 10u
/* Not PHP values: a raw address (the runtime's own tables, foreach by reference). */
#define PHP_PTR 11u

typedef struct PObj PObj;
typedef struct PClass PClass;
/* Every function PHP can call: a user function, a closure's body, a method, a native method of a builtin class. SELF is
 * the closure object (closures), $this (instance methods) or NULL; CALLED is the class static:: names (methods). */
typedef void (*PFn)(PV *ret, PV *args, int nargs, PObj *self, PClass *called);

/* Operators of phprt_binop and phprt_unop (the front end's numbering, php_lower.cpp). */
enum {
  PHPOP_ADD = 1, PHPOP_SUB, PHPOP_MUL, PHPOP_DIV, PHPOP_MOD, PHPOP_POW, PHPOP_CONCAT,
  PHPOP_BAND, PHPOP_BOR, PHPOP_BXOR, PHPOP_SL, PHPOP_SR,
  PHPOP_EQ, PHPOP_NE, PHPOP_IDENTICAL, PHPOP_NOT_IDENTICAL, PHPOP_LT, PHPOP_LE, PHPOP_GT, PHPOP_GE, PHPOP_SPACESHIP,
  PHPOP_NEG = 40, PHPOP_PLUS, PHPOP_BNOT, PHPOP_NOT, PHPOP_CAST_INT, PHPOP_CAST_DOUBLE, PHPOP_CAST_STRING,
  PHPOP_CAST_BOOL, PHPOP_CAST_ARRAY, PHPOP_CAST_OBJECT,
  PHPOP_PRE_INC = 60, PHPOP_PRE_DEC, PHPOP_POST_INC, PHPOP_POST_DEC
};

enum {
  PHPTYPE_INT = 1, PHPTYPE_FLOAT, PHPTYPE_STRING, PHPTYPE_BOOL, PHPTYPE_ARRAY, PHPTYPE_MIXED, PHPTYPE_VOID,
  PHPTYPE_CALLABLE, PHPTYPE_ITERABLE, PHPTYPE_OBJECT, PHPTYPE_CLASS /* an instance of the class named in phprt_coerce */,
  PHPTYPE_STATIC, PHPTYPE_NULL, PHPTYPE_FALSE, PHPTYPE_TRUE
};

/* The lowered program's entry point: the top-level code of the file (after the classes and functions are registered). */
void php_main(PV *ret, PV *args, int nargs, PObj *self, PClass *called);
/* The line of the `new` or `throw` being run (an exception's getLine()), and the file (__FILE__, set by php_main). */
extern int phprt_line;
extern int phprt_keep_ref;
void phprt_copy_ref(PV *dst, const PV *src);
void phprt_assign_ref_or_value(PV *dst, PV *src);
extern int phprt_caller_line; /* the line of the call, set by a user function's start */
extern const char *phprt_file;
/* declare(strict_types=1) of the file (typed properties), and the class of the code calling a builtin that takes a
 * callback (the visibility of [$this, 'm']); set by the IR. */
extern int phprt_strict;
extern PClass *phprt_scope;
/* The builtin classes; php_main calls it first. */
void phprt_init(void);

void phprt_frame_init(PV *frame, int n);
/* Constants and unset(): the value at DST becomes null, a boolean, an integer, the double whose bits are BITS, or
 * undefined. */
void phprt_set_null(PV *dst);
void phprt_set_bool(PV *dst, int b);
void phprt_set_long(PV *dst, int64_t v);
void phprt_set_double_bits(PV *dst, int64_t bits);
void phprt_unset_var(PV *dst);
void phprt_str(PV *dst, const char *bytes, int64_t len);
/* dst = src: a copy (an array gains a reference, so a write to either copies it first). DST is a place: when it holds a
 * reference, the value is written into the reference. */
void phprt_assign(PV *dst, const PV *src);
/* The temporary DST gets the value of SRC (DST is overwritten, never written through). */
void phprt_copy(PV *dst, const PV *src);
void phprt_move(PV *dst, PV *src);  /* a temporary's value moves to dst; src is left undefined */

/* References. phprt_assign_ref is `$dst = &$src` for the places DST and SRC (SRC becomes a reference when it is not;
 * DST stops being a holder of what it held). phprt_make_ref puts in the temporary SLOT a reference to the place TARGET
 * (a by-reference argument). phprt_bind_param binds the parameter DST to the argument ARG (a reference, or a value when
 * the caller could not pass one). phprt_release empties a place (unset, or a temporary that held a reference);
 * phprt_frame_release releases the N places of a frame (its variables and temporaries: the references and the arrays
 * they hold) when a function returns. */
void phprt_assign_ref(PV *dst, PV *src);
void phprt_make_ref(PV *slot, PV *target);
void phprt_bind_param(PV *dst, PV *arg);
void phprt_release(PV *slot);
/* A direct call hands its arguments over: set just before the call, cleared by the callee (php_lower, prologue). */
extern int phprt_args_owned;
void phprt_frame_release(PV *frame, int n);
/* `global $name` (the variable of the top-level code, registered by phprt_global_var) and `static $x` (STORAGE is a
 * 16-byte zeroed global of the module; phprt_static_fresh is 1 the first time, when the initializer runs). */
void phprt_global_var(const char *name, PV *place);
void phprt_bind_global(PV *dst, const char *name);
/* Whole programs. A file's code binds its variables to the current symbol table by name (phprt_global_var): the global
 * variables, or the including function's (phprt_symtab_add puts each of them in TABLE before phprt_include). */
void phprt_symtab_add(PV *table, const char *name, PV *place);
PV *phprt_global_place(const PV *key);
/* $$name in a function with a symbol table (TABLE; NULL: the file's current one) */
void phprt_symtab_get(PV *dst, PV *table, const PV *name, int quiet);
PV *phprt_symtab_place(PV *table, const PV *name);           /* $GLOBALS[KEY] for writing */
void phprt_symtab_unset(PV *table, const PV *name);          /* unset($$name) */
void phprt_globals_copy(PV *dst);                /* $GLOBALS read */
enum { PHPRT_INCLUDE = 0, PHPRT_INCLUDE_ONCE = 1, PHPRT_REQUIRE = 2, PHPRT_REQUIRE_ONCE = 3 };
void phprt_reg_file(const char *path, PFn fn);  /* the compiled files (build/.../files.c) */
/* PHPFE_ROOT: a path of the build's tree as the file system has it where the program runs (a rotating buffer, four
 * deep), and back (in place); getcwd seen as the build's tree */
const char *phprt_fs(const char *path);
void phprt_fs_back(char *buf, size_t size);
char *phprt_getcwd(char *buf, size_t size);
void phprt_fs_check(const char *entry); /* a note on stderr when ENTRY is not where the build left it */
void phprt_include(PV *dst, const PV *path, int kind, PV *symtab, PObj *self, PClass *scope);
void phprt_run_main(const char *path);
/* PATH (registered) run in the global scope; RET gets its return value (lib/poly's eval) */
void phprt_run_file(PV *ret, const char *path);
void phprt_run_prelude(PFn fn);
/* lib/poly: a context's own declarations, forgotten when it ends (phprt_obj.c); the class NAME or NULL */
void phprt_world_mark(int64_t mark[4]);
void phprt_world_reset(const int64_t mark[4]);
PClass *phprt_class_lookup(const char *name);
void phprt_unset_global(const PV *key);
/* Reflection: the serialized array of a function, a method or a class (php_lower.cpp's reflect_fn, reflect_class). */
void phprt_fn_reflect(PFn fn, const char *refl);
void phprt_method_reflect(PClass *cls, const char *name, const char *refl);
void phprt_class_reflect(PClass *cls, const char *refl);
void phprt_init_globals(int argc, char **argv, const char *script);
/* `prog --serve` (driver.c, phprt_http.inc): one request, in a process of its own */
typedef struct {
  const char *name, *value;
} PHttpHeader;
typedef struct {
  const char *method, *uri, *protocol; /* GET, /a/b?x=1, HTTP/1.1 */
  PHttpHeader *headers;
  int nheaders;
  const char *body;
  int64_t body_len;
  const char *remote_addr, *server_name;
  int remote_port, server_port;
  const char *docroot, *script_name, *script_filename, *path_info; /* path_info: NULL when none */
} PHttpReq;
extern int phprt_http_mode;
void phprt_http_begin(const PHttpReq *q);
int64_t phprt_http_respond(int fd, const char *body, size_t len, int status, int *keep);
PV *phprt_global_slot(const char *name);
void phprt_set_sapi(const char *sapi);
void phprt_autoload_register(const PV *callable, int prepend);
void phprt_autoload_unregister(const PV *callable);
void phprt_autoload_functions(PV *dst);
int phprt_static_fresh(PV *storage);
void phprt_binop(int op, PV *dst, const PV *a, const PV *b);
void phprt_unop(int op, PV *dst, const PV *a);
/* ++ and --: VAR is changed; DST (NULL when unused) gets the value before (POST) or after (PRE). */
void phprt_incdec(int op, PV *var, PV *dst);
int phprt_truthy(const PV *v);
/* isset of a variable: defined and not null. */
int phprt_isset(const PV *v);
void phprt_echo(const PV *v);
void phprt_out(const char *p, int64_t n); /* output (into the output buffers) */

/* Arrays. phprt_array_add appends (KEY NULL) or sets KEY in the array literal at ARR. phprt_dim_w returns the element of
 * CONTAINER at KEY (NULL: a new element at the end) for a write: an undefined or null container becomes an empty array,
 * and a shared array is copied first. phprt_dim_r reads CONTAINER[KEY] into DST; QUIET (for ?? and isset) neither warns
 * nor fails on a missing key or a non-array. phprt_isset_dim is isset(CONTAINER[KEY]). */
void phprt_new_array(PV *dst);
void phprt_array_add(PV *arr, const PV *key, const PV *val);
void phprt_array_add_ref(PV *arr, const PV *key, PV *ref);
void phprt_array_spread(PV *arr, const PV *src);
PV *phprt_dim_w(PV *container, const PV *key);
/* CONTAINER[KEY] = V (offsetSet for an ArrayAccess object); KEY NULL appends. */
void phprt_dim_assign(PV *container, const PV *key, const PV *v);
void phprt_dim_r(PV *dst, const PV *container, const PV *key, int quiet);
int phprt_isset_dim(const PV *container, const PV *key);
void phprt_unset_dim(PV *container, const PV *key);
/* CONTAINER[KEY] on the way to an unset (unset($a[k][...])): the element for a write when it exists (offsetGet for an
 * ArrayAccess object); otherwise a scratch null, and nothing is created, as php leaves a missing element missing. */
PV *phprt_dim_u(PV *container, const PV *key);

/* foreach by reference: ITER gets the address of the place SUBJECT (an array, separated), phprt_fe_fetch_ref binds VAL
 * to the next element (made a reference). */
void phprt_fe_reset_ref(PV *iter, PV *pos, PV *subject);
int phprt_fe_fetch_ref(PV *iter, PV *pos, PV *key, PV *val);
/* foreach by value: ITER gets the array (a reference to it), POS its position. phprt_fe_fetch returns 0 at the end, else
 * assigns the next value to VAL and its key to KEY (when not NULL) and returns 1. */
void phprt_fe_reset(PV *iter, PV *pos, const PV *subject);
int phprt_fe_fetch(PV *iter, PV *pos, PV *key, PV *val);

/* Calls. phprt_check_args raises PHP's ArgumentCountError when fewer than REQUIRED arguments were passed to the user
 * function NAME. phprt_builtin runs builtin ID of tools/phpfe/php_builtins.inc. phprt_variadic collects the arguments
 * from FIRST on into an array (a variadic parameter). */
void phprt_check_args(const char *name, int nargs, int required, int total);
/* whether argument I was given (a named call can skip one) */
int phprt_arg_given(const PV *args, int nargs, int i);
void phprt_variadic(PV *dst, PV *args, int nargs, int first);
/* The user functions, for callables ('name', call_user_func, ...): registered by php_main before the code runs. BYREF has
 * bit I set when parameter I is by reference. */
void phprt_reg_fn(const char *name, PFn fn, int64_t byref, const char *info);
/* A declared parameter or return type (TYPE: PHPTYPE_*), with NULLABLE for ?T: V is coerced in place as PHP's weak mode
 * does (STRICT: strict_types=1, where only int to float widens), or the TypeError is raised. ARGNO 0 is the return value
 * of FNAME; else PNAME is the parameter. */
void phprt_coerce(PV *v, int type, int nullable, int strict, const char *fname, int argno, const char *pname);
/* The same for a type the IR cannot pass as one number: TYPES is the type's text as PHP prints it (`?Foo`, `int|string`,
 * `A&B`), checked by the runtime. */
void phprt_coerce_t(PV *v, const char *types, int strict, const char *fname, int argno, const char *pname);
void phprt_builtin(int id, PV *ret, PV *args, int nargs);
/* exit/die: STATUS NULL is exit with no argument; a string is printed, an integer is the status. */
void phprt_exit(const PV *status);
/* compact, extract and get_defined_vars over the code's symbol table (NULL: the file's) */
void phprt_compact(PV *dst, PV *table, PV *args, int nargs);
void phprt_extract(PV *dst, PV *table, PV *args, int nargs);
void phprt_get_defined_vars(PV *dst, PV *table, PV *args, int nargs);
/* the end of the program: the shutdown functions, then the destructors of the objects (all still alive) */
void phprt_shutdown(void);
/* A runtime error: throws a new exception of class KIND (Error, TypeError, ...) with MESSAGE. Uncaught, it prints
 * `PHP Fatal error:  Uncaught KIND: MESSAGE in FILE:LINE` and the trace lines on stderr, status 255 (as the CLI with
 * display_errors off). */
__attribute__((noreturn)) void phprt_fatal(const char *kind, const char *msg);

/* ---------------------------------------------------------------- calls through values
 * A call whose function is known only when it runs (a closure, a callable, a method) is resolved into a PCall that
 * the IR keeps in three temporaries of its frame (PHPRT_CALL_SLOTS), then run with its arguments. */
typedef struct PCall {
  PFn fn;          /* NULL: builtin BUILTIN */
  PObj *self;
  PClass *called;
  int64_t byref;   /* bit I: parameter I by reference */
  int32_t builtin;
  int32_t flags;
  const char *name;
} PCall;
void phprt_resolve_fn(PCall *c, const char *name, const char *fallback);
#define PHPRT_CALL_SLOTS 3
/* $f(...), call_user_func: a closure, 'name', 'Class::method', [obj, 'm'], [Class, 'm'], an object with __invoke. */
void phprt_resolve_callable(PCall *c, const PV *callable);
/* $obj->name(...) (SCOPE: the class of the code, for visibility; NULLSAFE: ?-> with a null object makes no call). */
void phprt_resolve_method(PCall *c, const PV *obj, const char *name, PClass *scope);
/* CLS::name(...); THIS: $this of the caller (a non-static method called as parent::m() keeps it); KIND: 0 a class by
 * name, 1 self, 2 parent, 3 static (forwarding the called class CALLED). */
void phprt_resolve_static(PCall *c, PClass *cls, const char *name, PObj *self, PClass *called, PClass *scope, int kind);
/* new CLS(...): DST gets the object; C resolves its constructor (a call of nothing when the class has none). */
void phprt_resolve_new(PCall *c, PV *dst, PClass *cls, PClass *scope);
int phprt_call_byref(const PCall *c, int i);
void phprt_call(PCall *c, PV *ret, PV *args, int nargs);
/* f(...$xs): the call with the arguments listed by the array LIST. */
/* func_num_args(), func_get_args() and func_get_arg(I) (I NULL: all) of the function's ARGS. */
void phprt_func_num_args(PV *dst, int nargs);
void phprt_func_get_args(PV *dst, PV *args, int nargs, const PV *i);
void phprt_call_spread(PCall *c, PV *ret, const PV *list);

/* ---------------------------------------------------------------- closures */
/* function (...) use (...) { }: DST gets the closure of FN; NUSES values are bound with phprt_closure_bind (BYREF: VAL
 * is a place, bound by reference). In the closure's body, phprt_closure_use copies or binds use I into SLOT;
 * phprt_closure_this gives $this. NAME is {closure}. */
/* INFO, for var_dump: the bound variables' names, '|', the parameters ("&$b" by reference, "$c?" optional), each
 * list separated by spaces. */
void phprt_closure_new(PV *dst, PFn fn, int64_t byref, int nuses, int is_static, PObj *self, PClass *scope, PClass *called,
                       const char *info);
void phprt_closure_bind(PV *clo, int i, PV *val, int byref);
void phprt_closure_use(PObj *self, int i, PV *slot);
PObj *phprt_closure_this(PObj *self);
/* The class context of the code of a closure: its scope (self::, visibility) and called class (static::). */
PClass *phprt_closure_scope(PObj *self);
PClass *phprt_closure_called(PObj *self);
/* strlen(...), $o->m(...), A::m(...): the callable C (resolved) as a Closure. */
void phprt_closure_from_call(PV *dst, PCall *c);

/* ---------------------------------------------------------------- classes and objects */
/* Class declarations, at start-up (php_main): phprt_class_begin creates the class NAME (FLAGS: PHPCLASS_*), extending
 * PARENT (NULL: none) and implementing the interfaces of phprt_class_iface; the members follow, then phprt_class_end
 * links it (inherits from the parent, checks abstract methods). Constant expressions of members (defaults, constants)
 * are evaluated after every class is declared: phprt_class_const_set, phprt_class_prop_default. */
enum { PHPCLASS_ABSTRACT = 1, PHPCLASS_FINAL = 2, PHPCLASS_INTERFACE = 4, PHPCLASS_TRAIT = 8, PHPCLASS_ENUM = 16,
       PHPCLASS_READONLY = 32, PHPCLASS_DYNAMIC = 64 /* #[AllowDynamicProperties], kept by subclasses */ };
enum { PHPM_PUBLIC = 1, PHPM_PROTECTED = 2, PHPM_PRIVATE = 4, PHPM_STATIC = 8, PHPM_ABSTRACT = 16, PHPM_FINAL = 32,
       PHPM_READONLY = 64 };
PClass *phprt_class_begin(const char *name, const char *parent, int flags);
void phprt_class_iface(PClass *cls, const char *iface);
void phprt_class_method(PClass *cls, const char *name, PFn fn, int flags, int64_t byref, const char *info);
/* A property: TYPE is its declared type's text (NULL: none; a typed property starts uninitialized). */
void phprt_class_prop(PClass *cls, const char *name, int flags, const char *type);
void phprt_class_prop_default(PClass *cls, const char *name, const PV *v);
void phprt_class_const(PClass *cls, const char *name, int flags);
void phprt_class_const_set(PClass *cls, const char *name, const PV *v);
void phprt_class_case(PClass *cls, const char *name);
void phprt_class_case_set(PClass *cls, const char *name, const PV *v);
void phprt_class_end(PClass *cls);
/* The class's constant expressions (constants, property defaults) evaluated by INIT on its first use, as php's are:
 * a constant, a static property, new, or Reflection. INIT is called with the class as CALLED. */
void phprt_class_init(PClass *cls, PFn init);
/* use T; T::m insteadof U; m as [visibility] [alias]; (a trait's members are the class's own, copied at class_end) */
void phprt_class_use(PClass *cls, const char *trait);
void phprt_class_trait_exclude(PClass *cls, const char *trait, const char *method);
void phprt_class_trait_alias(PClass *cls, const char *trait, const char *method, const char *alias, int flags);
/* The class a trait method's code runs as: the one whose method table holds FN (from SELF's class or CALLED). */
PClass *phprt_method_scope(PClass *called, PObj *self, const char *lname, PFn fn);
/* An enum's cases(), from() and tryFrom() (BACKED). */
void phprt_enum_methods(PClass *cls, int backed);
/* The class NAME (Error "Class "NAME" not found" when there is none); the parent of CLS. */
PClass *phprt_class(const char *name);
PClass *phprt_class_cached(PClass **slot, const char *name);
int phprt_class_ready(PClass **slot);
/* generators: a generator function's call makes the Generator (phprt_gen_new) unless phprt_gen_starting(args) says
 * the runtime is starting its body; yield and yield from give the value sent back. */
int phprt_gen_starting(PV *args);
void phprt_gen_new(PV *ret, PFn fn, PV *args, int nargs, PObj *self, PClass *called);
void phprt_yield(PV *dst, const PV *key, const PV *value);
void phprt_yield_from(PV *dst, const PV *src);
PClass *phprt_class_parent(PClass *cls);
/* The class of the object in V (static::class, $obj::CONST); its name as a string. */
PClass *phprt_class_of(const PV *v);
void phprt_class_name(PV *dst, PClass *cls);
void phprt_set_obj(PV *dst, PObj *o);
/* Properties: phprt_prop_r reads OBJ->NAME into DST (QUIET for ?? and isset); phprt_prop_w gives the place for a
 * write (OBJ is a place: an undefined or null variable is an Error); phprt_prop_assign writes V (with the property's
 * type and readonly checks) and gives the value written. SCOPE is the class of the code (visibility). */
void phprt_prop_r(PV *dst, const PV *obj, const char *name, PClass *scope, int quiet);
PV *phprt_prop_w(PV *obj, const char *name, PClass *scope);
void phprt_prop_assign(PV *dst, PV *obj, const char *name, const PV *v, PClass *scope);
int phprt_isset_prop(const PV *obj, const char *name, PClass *scope);
void phprt_unset_prop(PV *obj, const char *name, PClass *scope);
/* Static properties and class constants of CLS. */
PV *phprt_sprop(PClass *cls, const char *name, PClass *scope);
PV *phprt_sprop_w(PClass *cls, const char *name, PClass *scope); /* a place: no uninitialized check */
/* isset, ??, empty: the value, or null when undeclared, inaccessible or uninitialized */
void phprt_sprop_q(PV *dst, PClass *cls, const char *name, PClass *scope);
void phprt_cconst(PV *dst, PClass *cls, const char *name, PClass *scope);
int phprt_instanceof(const PV *v, PClass *cls);
/* instanceof NAME with a class that may not exist (false then). */
int phprt_instanceof_name(const PV *v, const char *name);
int phprt_instanceof_dyn(const PV *v, const PV *cls);
void phprt_clone(PV *dst, const PV *v, PClass *scope);

/* ---------------------------------------------------------------- exceptions */
/* try: phprt_try_push gives the jmp_buf the IR calls _setjmp on (a throw returns there with 1, the handler popped);
 * phprt_try_pop pops it when the try block ends. phprt_throw throws the object V (TypeError when it is not a
 * Throwable). In a catch: phprt_exc_is tests the exception against a class name, phprt_exc_take moves it into DST (the
 * catch variable, or a temporary kept for a finally), phprt_rethrow throws it again. */
void *phprt_try_push(void);
void phprt_try_pop(void);
/* @expr: warnings and deprecations are not shown until phprt_silence_end(the value begin returned) */
extern int phprt_silence;
int phprt_silence_begin(void);
void phprt_silence_end(int saved);
void phprt_throw(const PV *v);
int phprt_exc_is(const char *cls);
void phprt_exc_take(PV *dst);
void phprt_rethrow(const PV *v);
/* A match without an arm for V: UnhandledMatchError. */
void phprt_match_error(const PV *v);
/* Constants: define() and const NAME = ...; phprt_constant reads one (Error "Undefined constant" when missing). */
/* A literal array of literals: decoded from DATA (php_lower's const_array bytes) into CACHE once, then copied. */
/* A member name computed at run time ($o->$name): its string, NUL-terminated (never freed). */
const char *phprt_name(const PV *v);
void phprt_array_const(PV *dst, PV *cache, const char *data, long len);
void phprt_define(const char *name, const PV *v);
void phprt_constant(PV *dst, const char *name);
void phprt_constant_ns(PV *dst, const char *name, const char *fallback);

#endif /* NFCXX_PHPRT_H */
