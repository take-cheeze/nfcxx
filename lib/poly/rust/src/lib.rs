//! nfcpoly from Rust: evaluate Ruby, Lua, Python, JavaScript, PHP, ... (the backends linked into the program) and share
//! functions and objects with them. A safe layer over the C API of `lib/poly/nfcpoly.h` (docs/notes/poly.md, "The C API").
//!
//! ```ignore
//! let mut ctx = nfcpoly::Context::new();
//! ctx.bind_fn("twice", 1, 1, |args| Ok(nfcpoly::Value::from(args[0].as_i64()? * 2)))?;
//! let v = ctx.eval("ast", "return twice(21)")?;
//! assert_eq!(v.as_i64()?, 42);
//! ```
//!
//! The C++ side is built by nfcxx and the program is linked by it (tests/poly/rust/run.sh). Neither `Context` nor `Value`
//! is `Send`: like the C++ API, one context per thread.
#![allow(non_camel_case_types)]

use std::any::Any;
use std::ffi::{CStr, CString};
use std::fmt;
use std::marker::PhantomData;
use std::os::raw::{c_char, c_int, c_void};
use std::ptr;

/// The C API, as declared in nfcpoly.h.
pub mod ffi {
    use std::os::raw::{c_char, c_int, c_void};

    pub type nfcpoly_status = c_int;
    pub const NFCPOLY_OK: nfcpoly_status = 0;
    pub const NFCPOLY_ERR_UNSUPPORTED: nfcpoly_status = 1;
    pub const NFCPOLY_ERR_SYNTAX: nfcpoly_status = 2;
    pub const NFCPOLY_ERR_SCRIPT: nfcpoly_status = 3;
    pub const NFCPOLY_ERR_CONVERSION: nfcpoly_status = 4;
    pub const NFCPOLY_ERR_HOST: nfcpoly_status = 5;
    pub const NFCPOLY_ERR_ARGUMENT: nfcpoly_status = 6;
    pub const NFCPOLY_ERR_OTHER: nfcpoly_status = 7;

    pub type nfcpoly_kind = c_int;
    pub const NFCPOLY_NIL: nfcpoly_kind = 0;
    pub const NFCPOLY_BOOL: nfcpoly_kind = 1;
    pub const NFCPOLY_INT: nfcpoly_kind = 2;
    pub const NFCPOLY_FLOAT: nfcpoly_kind = 3;
    pub const NFCPOLY_STRING: nfcpoly_kind = 4;
    pub const NFCPOLY_ARRAY: nfcpoly_kind = 5;
    pub const NFCPOLY_OBJECT: nfcpoly_kind = 6;
    pub const NFCPOLY_SCRIPT: nfcpoly_kind = 7;

    #[repr(C)]
    pub struct nfcpoly_context {
        _p: [u8; 0],
    }
    #[repr(C)]
    pub struct nfcpoly_value {
        _p: [u8; 0],
    }
    #[repr(C)]
    pub struct nfcpoly_class {
        _p: [u8; 0],
    }

    pub type nfcpoly_fn = unsafe extern "C" fn(
        ud: *mut c_void,
        args: *const *const nfcpoly_value,
        nargs: usize,
        result: *mut *mut nfcpoly_value,
    ) -> nfcpoly_status;
    pub type nfcpoly_method = unsafe extern "C" fn(
        ud: *mut c_void,
        this: *mut c_void,
        args: *const *const nfcpoly_value,
        nargs: usize,
        result: *mut *mut nfcpoly_value,
    ) -> nfcpoly_status;
    pub type nfcpoly_ctor = unsafe extern "C" fn(
        ud: *mut c_void,
        args: *const *const nfcpoly_value,
        nargs: usize,
        obj: *mut *mut c_void,
    ) -> nfcpoly_status;
    pub type nfcpoly_getter = unsafe extern "C" fn(ud: *mut c_void, result: *mut *mut nfcpoly_value) -> nfcpoly_status;
    pub type nfcpoly_setter = unsafe extern "C" fn(ud: *mut c_void, value: *const nfcpoly_value) -> nfcpoly_status;

    extern "C" {
        pub fn nfcpoly_error_status() -> nfcpoly_status;
        pub fn nfcpoly_error_class() -> *const c_char;
        pub fn nfcpoly_error_message() -> *const c_char;
        pub fn nfcpoly_error_backtrace_len() -> usize;
        pub fn nfcpoly_error_backtrace_at(i: usize) -> *const c_char;
        pub fn nfcpoly_error_clear();

        pub fn nfcpoly_language(i: usize) -> *const c_char;
        pub fn nfcpoly_context_new() -> *mut nfcpoly_context;
        pub fn nfcpoly_context_free(ctx: *mut nfcpoly_context);
        pub fn nfcpoly_eval(
            ctx: *mut nfcpoly_context,
            language: *const c_char,
            code: *const c_char,
            len: isize,
            out: *mut *mut nfcpoly_value,
        ) -> nfcpoly_status;

        pub fn nfcpoly_value_nil() -> *mut nfcpoly_value;
        pub fn nfcpoly_value_bool(b: c_int) -> *mut nfcpoly_value;
        pub fn nfcpoly_value_int(i: i64) -> *mut nfcpoly_value;
        pub fn nfcpoly_value_float(d: f64) -> *mut nfcpoly_value;
        pub fn nfcpoly_value_string(s: *const c_char, len: isize) -> *mut nfcpoly_value;
        pub fn nfcpoly_value_array(items: *const *const nfcpoly_value, n: usize) -> *mut nfcpoly_value;
        pub fn nfcpoly_value_copy(v: *const nfcpoly_value) -> *mut nfcpoly_value;
        pub fn nfcpoly_value_free(v: *mut nfcpoly_value);
        pub fn nfcpoly_value_kind(v: *const nfcpoly_value) -> nfcpoly_kind;
        pub fn nfcpoly_value_as_bool(v: *const nfcpoly_value, out: *mut c_int) -> nfcpoly_status;
        pub fn nfcpoly_value_as_int(v: *const nfcpoly_value, out: *mut i64) -> nfcpoly_status;
        pub fn nfcpoly_value_as_float(v: *const nfcpoly_value, out: *mut f64) -> nfcpoly_status;
        pub fn nfcpoly_value_as_string(v: *mut nfcpoly_value, ptr: *mut *const c_char, len: *mut usize) -> nfcpoly_status;
        pub fn nfcpoly_value_array_len(v: *mut nfcpoly_value, out: *mut usize) -> nfcpoly_status;
        pub fn nfcpoly_value_array_get(v: *mut nfcpoly_value, i: usize, out: *mut *mut nfcpoly_value) -> nfcpoly_status;
        pub fn nfcpoly_value_inspect(v: *mut nfcpoly_value) -> *const c_char;
        pub fn nfcpoly_value_class_name(v: *mut nfcpoly_value) -> *const c_char;
        pub fn nfcpoly_value_call(
            v: *const nfcpoly_value,
            method: *const c_char,
            args: *const *const nfcpoly_value,
            nargs: usize,
            out: *mut *mut nfcpoly_value,
        ) -> nfcpoly_status;
        pub fn nfcpoly_value_execute(
            v: *const nfcpoly_value,
            args: *const *const nfcpoly_value,
            nargs: usize,
            out: *mut *mut nfcpoly_value,
        ) -> nfcpoly_status;

        pub fn nfcpoly_raise(cls: *const c_char, message: *const c_char) -> nfcpoly_status;
        pub fn nfcpoly_bind_fn(
            ctx: *mut nfcpoly_context,
            name: *const c_char,
            min_args: c_int,
            max_args: c_int,
            f: nfcpoly_fn,
            ud: *mut c_void,
            free_ud: Option<unsafe extern "C" fn(*mut c_void)>,
        ) -> nfcpoly_status;
        pub fn nfcpoly_set(ctx: *mut nfcpoly_context, name: *const c_char, value: *const nfcpoly_value) -> nfcpoly_status;
        pub fn nfcpoly_bind_variable(
            ctx: *mut nfcpoly_context,
            name: *const c_char,
            get: nfcpoly_getter,
            set: Option<nfcpoly_setter>,
            ud: *mut c_void,
            free_ud: Option<unsafe extern "C" fn(*mut c_void)>,
        ) -> nfcpoly_status;
        pub fn nfcpoly_def_class(
            ctx: *mut nfcpoly_context,
            name: *const c_char,
            destroy: Option<unsafe extern "C" fn(*mut c_void)>,
            out: *mut *mut nfcpoly_class,
        ) -> nfcpoly_status;
        pub fn nfcpoly_class_ctor(
            cls: *mut nfcpoly_class,
            min_args: c_int,
            max_args: c_int,
            f: nfcpoly_ctor,
            ud: *mut c_void,
        ) -> nfcpoly_status;
        pub fn nfcpoly_class_method(
            cls: *mut nfcpoly_class,
            name: *const c_char,
            min_args: c_int,
            max_args: c_int,
            f: nfcpoly_method,
            ud: *mut c_void,
        ) -> nfcpoly_status;
        pub fn nfcpoly_class_property(
            cls: *mut nfcpoly_class,
            name: *const c_char,
            get: nfcpoly_method,
            set: Option<nfcpoly_method>,
            ud: *mut c_void,
        ) -> nfcpoly_status;
        pub fn nfcpoly_value_object(cls: *mut nfcpoly_class, obj: *mut c_void, owned: c_int) -> *mut nfcpoly_value;
        pub fn nfcpoly_value_as_object(
            v: *const nfcpoly_value,
            cls: *mut nfcpoly_class,
            allow_nil: c_int,
            out: *mut *mut c_void,
        ) -> nfcpoly_status;
    }
}

// ---- errors ------------------------------------------------------------------------------------------------------------

/// What failed: the C API's status.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ErrorKind {
    Unsupported,
    Syntax,
    Script,
    Conversion,
    Host,
    Argument,
    Other,
}

/// An error of the library, a script error nothing rescued, or an error a bound function raised.
#[derive(Clone, Debug)]
pub struct Error {
    pub kind: ErrorKind,
    /// The script's class of the error ("ZeroDivisionError", "LuaError", ...), or the class given to `Error::raise`.
    pub class: String,
    pub message: String,
    pub backtrace: Vec<String>,
    status: ffi::nfcpoly_status,
    raised: bool, // made by Error::raise, not taken from the C API's last error
}

impl Error {
    /// An error for a bound function to return: the script sees a host error with this message, and an eval that nothing
    /// rescued it in fails with `ErrorKind::Host` and this class and message.
    pub fn raise(class: &str, message: &str) -> Error {
        Error {
            kind: ErrorKind::Host,
            class: class.to_string(),
            message: message.to_string(),
            backtrace: Vec::new(),
            status: ffi::NFCPOLY_ERR_HOST,
            raised: true,
        }
    }

    fn last(status: ffi::nfcpoly_status) -> Error {
        unsafe {
            let n = ffi::nfcpoly_error_backtrace_len();
            let backtrace = (0..n).map(|i| cstr(ffi::nfcpoly_error_backtrace_at(i))).collect();
            Error {
                kind: kind_of(status),
                class: cstr(ffi::nfcpoly_error_class()),
                message: cstr(ffi::nfcpoly_error_message()),
                backtrace,
                status,
                raised: false,
            }
        }
    }

    // The status a callback returns for this error: the C API's own failure as it is (its exception is what the script
    // then sees: a script error as itself), or one raised now.
    fn to_status(&self) -> ffi::nfcpoly_status {
        if !self.raised && unsafe { ffi::nfcpoly_error_status() } == self.status {
            return self.status;
        }
        let cls = CString::new(self.class.replace('\0', "")).unwrap_or_default();
        let msg = CString::new(self.message.replace('\0', "")).unwrap_or_default();
        unsafe { ffi::nfcpoly_raise(cls.as_ptr(), msg.as_ptr()) }
    }
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{}: {}", self.class, self.message)
    }
}
impl std::error::Error for Error {}

pub type Result<T> = std::result::Result<T, Error>;

fn kind_of(status: ffi::nfcpoly_status) -> ErrorKind {
    match status {
        ffi::NFCPOLY_ERR_UNSUPPORTED => ErrorKind::Unsupported,
        ffi::NFCPOLY_ERR_SYNTAX => ErrorKind::Syntax,
        ffi::NFCPOLY_ERR_SCRIPT => ErrorKind::Script,
        ffi::NFCPOLY_ERR_CONVERSION => ErrorKind::Conversion,
        ffi::NFCPOLY_ERR_HOST => ErrorKind::Host,
        ffi::NFCPOLY_ERR_ARGUMENT => ErrorKind::Argument,
        _ => ErrorKind::Other,
    }
}

unsafe fn cstr(p: *const c_char) -> String {
    if p.is_null() {
        String::new()
    } else {
        CStr::from_ptr(p).to_string_lossy().into_owned()
    }
}

fn check(status: ffi::nfcpoly_status) -> Result<()> {
    if status == ffi::NFCPOLY_OK {
        Ok(())
    } else {
        Err(Error::last(status))
    }
}

fn c_name(name: &str) -> Result<CString> {
    CString::new(name).map_err(|_| Error {
        kind: ErrorKind::Argument,
        class: "ArgumentError".into(),
        message: format!("{:?} contains a NUL", name),
        backtrace: Vec::new(),
        status: ffi::NFCPOLY_ERR_ARGUMENT,
        raised: true,
    })
}

/// The languages linked into the program.
pub fn languages() -> Vec<String> {
    let mut out = Vec::new();
    let mut i = 0;
    loop {
        let p = unsafe { ffi::nfcpoly_language(i) };
        if p.is_null() {
            return out;
        }
        out.push(unsafe { cstr(p) });
        i += 1;
    }
}

// ---- values ------------------------------------------------------------------------------------------------------------

/// The kind of a value (see `nfcpoly_kind` in nfcpoly.h).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    Nil,
    Bool,
    Int,
    Float,
    String,
    Array,
    Object,
    Script,
}

/// A value: plain data, or a reference to a script value (kept alive while the `Value` lives). It may outlive its context.
pub struct Value {
    raw: *mut ffi::nfcpoly_value,
    _not_send: PhantomData<*mut ()>,
}

impl Value {
    fn from_raw(raw: *mut ffi::nfcpoly_value) -> Value {
        assert!(!raw.is_null(), "nfcpoly: out of memory");
        Value { raw, _not_send: PhantomData }
    }
    pub fn nil() -> Value {
        Value::from_raw(unsafe { ffi::nfcpoly_value_nil() })
    }
    pub fn array(items: &[Value]) -> Value {
        let ptrs: Vec<*const ffi::nfcpoly_value> = items.iter().map(|v| v.raw as *const _).collect();
        Value::from_raw(unsafe { ffi::nfcpoly_value_array(ptrs.as_ptr(), ptrs.len()) })
    }
    pub fn as_raw(&self) -> *mut ffi::nfcpoly_value {
        self.raw
    }

    pub fn kind(&self) -> Kind {
        match unsafe { ffi::nfcpoly_value_kind(self.raw) } {
            ffi::NFCPOLY_NIL => Kind::Nil,
            ffi::NFCPOLY_BOOL => Kind::Bool,
            ffi::NFCPOLY_INT => Kind::Int,
            ffi::NFCPOLY_FLOAT => Kind::Float,
            ffi::NFCPOLY_STRING => Kind::String,
            ffi::NFCPOLY_ARRAY => Kind::Array,
            ffi::NFCPOLY_OBJECT => Kind::Object,
            _ => Kind::Script,
        }
    }
    pub fn is_nil(&self) -> bool {
        self.kind() == Kind::Nil
    }
    pub fn as_bool(&self) -> Result<bool> {
        let mut b: c_int = 0;
        check(unsafe { ffi::nfcpoly_value_as_bool(self.raw, &mut b) })?;
        Ok(b != 0)
    }
    pub fn as_i64(&self) -> Result<i64> {
        let mut x = 0i64;
        check(unsafe { ffi::nfcpoly_value_as_int(self.raw, &mut x) })?;
        Ok(x)
    }
    pub fn as_f64(&self) -> Result<f64> {
        let mut x = 0f64;
        check(unsafe { ffi::nfcpoly_value_as_float(self.raw, &mut x) })?;
        Ok(x)
    }
    /// The bytes of a string value.
    pub fn as_bytes(&self) -> Result<Vec<u8>> {
        let mut p: *const c_char = ptr::null();
        let mut n = 0usize;
        check(unsafe { ffi::nfcpoly_value_as_string(self.raw, &mut p, &mut n) })?;
        Ok(unsafe { std::slice::from_raw_parts(p as *const u8, n) }.to_vec())
    }
    /// A string value as UTF-8 (other bytes are replaced).
    pub fn as_string(&self) -> Result<String> {
        Ok(String::from_utf8_lossy(&self.as_bytes()?).into_owned())
    }
    /// The elements of an array value.
    pub fn as_vec(&self) -> Result<Vec<Value>> {
        let mut n = 0usize;
        check(unsafe { ffi::nfcpoly_value_array_len(self.raw, &mut n) })?;
        (0..n)
            .map(|i| {
                let mut e = ptr::null_mut();
                check(unsafe { ffi::nfcpoly_value_array_get(self.raw, i, &mut e) })?;
                Ok(Value::from_raw(e))
            })
            .collect()
    }
    /// The script's own text for the value.
    pub fn inspect(&self) -> String {
        unsafe { cstr(ffi::nfcpoly_value_inspect(self.raw)) }
    }
    /// The script's name of the value's type.
    pub fn class_name(&self) -> String {
        unsafe { cstr(ffi::nfcpoly_value_class_name(self.raw)) }
    }
    /// self.method(args...) in the value's language.
    pub fn call(&self, method: &str, args: &[Value]) -> Result<Value> {
        let m = c_name(method)?;
        let ptrs: Vec<*const ffi::nfcpoly_value> = args.iter().map(|v| v.raw as *const _).collect();
        let mut out = ptr::null_mut();
        check(unsafe { ffi::nfcpoly_value_call(self.raw, m.as_ptr(), ptrs.as_ptr(), ptrs.len(), &mut out) })?;
        Ok(Value::from_raw(out))
    }
    /// self(args...): a Ruby Proc, a Lua function, a Python callable, a PHP closure, ...
    pub fn execute(&self, args: &[Value]) -> Result<Value> {
        let ptrs: Vec<*const ffi::nfcpoly_value> = args.iter().map(|v| v.raw as *const _).collect();
        let mut out = ptr::null_mut();
        check(unsafe { ffi::nfcpoly_value_execute(self.raw, ptrs.as_ptr(), ptrs.len(), &mut out) })?;
        Ok(Value::from_raw(out))
    }
    /// The Rust object of a value of the class `cls`.
    pub fn as_object<'a, T: 'static>(&'a self, cls: &Class<T>) -> Result<&'a mut T> {
        let mut p: *mut c_void = ptr::null_mut();
        check(unsafe { ffi::nfcpoly_value_as_object(self.raw, cls.raw, 0, &mut p) })?;
        Ok(unsafe { &mut *(p as *mut T) })
    }
}

impl Clone for Value {
    fn clone(&self) -> Value {
        Value::from_raw(unsafe { ffi::nfcpoly_value_copy(self.raw) })
    }
}
impl Drop for Value {
    fn drop(&mut self) {
        unsafe { ffi::nfcpoly_value_free(self.raw) }
    }
}
impl fmt::Debug for Value {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "Value({})", self.inspect())
    }
}

impl From<bool> for Value {
    fn from(b: bool) -> Value {
        Value::from_raw(unsafe { ffi::nfcpoly_value_bool(b as c_int) })
    }
}
impl From<i64> for Value {
    fn from(x: i64) -> Value {
        Value::from_raw(unsafe { ffi::nfcpoly_value_int(x) })
    }
}
impl From<i32> for Value {
    fn from(x: i32) -> Value {
        Value::from(x as i64)
    }
}
impl From<f64> for Value {
    fn from(x: f64) -> Value {
        Value::from_raw(unsafe { ffi::nfcpoly_value_float(x) })
    }
}
impl From<&str> for Value {
    fn from(s: &str) -> Value {
        Value::from_raw(unsafe { ffi::nfcpoly_value_string(s.as_ptr() as *const c_char, s.len() as isize) })
    }
}
impl From<String> for Value {
    fn from(s: String) -> Value {
        Value::from(s.as_str())
    }
}
impl From<()> for Value {
    fn from(_: ()) -> Value {
        Value::nil()
    }
}

// ---- callbacks ---------------------------------------------------------------------------------------------------------

type Fn_ = dyn FnMut(&[Value]) -> Result<Value>;

unsafe fn borrowed_args(args: *const *const ffi::nfcpoly_value, n: usize) -> Vec<Value> {
    (0..n).map(|i| Value::from_raw(ffi::nfcpoly_value_copy(*args.add(i)))).collect()
}

// Runs F, turning its error (or a panic) into the status the C side expects, and its value into *result.
fn finish(r: std::thread::Result<Result<Value>>, result: *mut *mut ffi::nfcpoly_value) -> ffi::nfcpoly_status {
    match r {
        Ok(Ok(v)) => {
            unsafe { *result = ffi::nfcpoly_value_copy(v.raw) };
            ffi::NFCPOLY_OK
        }
        Ok(Err(e)) => e.to_status(),
        Err(_) => Error::raise("RustPanic", "a bound Rust function panicked").to_status(),
    }
}

unsafe extern "C" fn fn_tramp(
    ud: *mut c_void,
    args: *const *const ffi::nfcpoly_value,
    n: usize,
    result: *mut *mut ffi::nfcpoly_value,
) -> ffi::nfcpoly_status {
    let f = &mut *(ud as *mut Box<Fn_>);
    let argv = borrowed_args(args, n);
    finish(std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| f(&argv))), result)
}

struct VarFns {
    get: Box<dyn FnMut() -> Result<Value>>,
    set: Option<Box<dyn FnMut(&Value) -> Result<()>>>,
}
unsafe extern "C" fn get_tramp(ud: *mut c_void, result: *mut *mut ffi::nfcpoly_value) -> ffi::nfcpoly_status {
    let v = &mut *(ud as *mut VarFns);
    finish(std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| (v.get)())), result)
}
unsafe extern "C" fn set_tramp(ud: *mut c_void, value: *const ffi::nfcpoly_value) -> ffi::nfcpoly_status {
    let v = &mut *(ud as *mut VarFns);
    let arg = Value::from_raw(ffi::nfcpoly_value_copy(value));
    let mut sink = ptr::null_mut();
    let r = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        (v.set.as_mut().expect("setter"))(&arg).map(|_| Value::nil())
    }));
    let st = finish(r, &mut sink);
    ffi::nfcpoly_value_free(sink);
    st
}

type MethodFn<T> = dyn FnMut(&mut T, &[Value]) -> Result<Value>;
type CtorFn<T> = dyn FnMut(&[Value]) -> Result<T>;

unsafe extern "C" fn method_tramp<T: 'static>(
    ud: *mut c_void,
    this: *mut c_void,
    args: *const *const ffi::nfcpoly_value,
    n: usize,
    result: *mut *mut ffi::nfcpoly_value,
) -> ffi::nfcpoly_status {
    let f = &mut *(ud as *mut Box<MethodFn<T>>);
    let obj = &mut *(this as *mut T);
    let argv = borrowed_args(args, n);
    finish(std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| f(obj, &argv))), result)
}
unsafe extern "C" fn ctor_tramp<T: 'static>(
    ud: *mut c_void,
    args: *const *const ffi::nfcpoly_value,
    n: usize,
    obj: *mut *mut c_void,
) -> ffi::nfcpoly_status {
    let f = &mut *(ud as *mut Box<CtorFn<T>>);
    let argv = borrowed_args(args, n);
    match std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| f(&argv))) {
        Ok(Ok(t)) => {
            *obj = Box::into_raw(Box::new(t)) as *mut c_void;
            ffi::NFCPOLY_OK
        }
        Ok(Err(e)) => e.to_status(),
        Err(_) => Error::raise("RustPanic", "a Rust constructor panicked").to_status(),
    }
}
unsafe extern "C" fn drop_box<T>(p: *mut c_void) {
    drop(Box::from_raw(p as *mut T));
}

// ---- contexts and classes ----------------------------------------------------------------------------------------------

/// A context: the languages' interpreters (each started on first use) and what is shared with them.
pub struct Context {
    raw: *mut ffi::nfcpoly_context,
    keep: Vec<Box<dyn Any>>, // the closures the C side points at: dropped after the context is freed
}

impl Default for Context {
    fn default() -> Self {
        Self::new()
    }
}

impl Context {
    pub fn new() -> Context {
        let raw = unsafe { ffi::nfcpoly_context_new() };
        assert!(!raw.is_null(), "nfcpoly: out of memory");
        Context { raw, keep: Vec::new() }
    }

    /// Runs `code` in `language` and returns its value.
    pub fn eval(&mut self, language: &str, code: &str) -> Result<Value> {
        let lang = c_name(language)?;
        let mut out = ptr::null_mut();
        check(unsafe {
            ffi::nfcpoly_eval(self.raw, lang.as_ptr(), code.as_ptr() as *const c_char, code.len() as isize, &mut out)
        })?;
        Ok(Value::from_raw(out))
    }

    /// A script can call `name(args...)` with `min_args..=max_args` arguments (the missing ones are nil).
    pub fn bind_fn<F>(&mut self, name: &str, min_args: i32, max_args: i32, f: F) -> Result<&mut Self>
    where
        F: FnMut(&[Value]) -> Result<Value> + 'static,
    {
        let n = c_name(name)?;
        let mut b: Box<Box<Fn_>> = Box::new(Box::new(f));
        let ud = &mut *b as *mut Box<Fn_> as *mut c_void;
        check(unsafe { ffi::nfcpoly_bind_fn(self.raw, n.as_ptr(), min_args, max_args, fn_tramp, ud, None) })?;
        self.keep.push(b);
        Ok(self)
    }

    /// A script sees `name` as a global holding a copy of `value`.
    pub fn set(&mut self, name: &str, value: &Value) -> Result<&mut Self> {
        let n = c_name(name)?;
        check(unsafe { ffi::nfcpoly_set(self.raw, n.as_ptr(), value.raw) })?;
        Ok(self)
    }

    /// A script sees `name` as a variable read through `get` and written through `set` (None: read only).
    pub fn bind_variable<G>(
        &mut self,
        name: &str,
        get: G,
        set: Option<Box<dyn FnMut(&Value) -> Result<()>>>,
    ) -> Result<&mut Self>
    where
        G: FnMut() -> Result<Value> + 'static,
    {
        let n = c_name(name)?;
        let has_set = set.is_some();
        let mut b = Box::new(VarFns { get: Box::new(get), set });
        let ud = &mut *b as *mut VarFns as *mut c_void;
        check(unsafe {
            ffi::nfcpoly_bind_variable(
                self.raw,
                n.as_ptr(),
                get_tramp,
                if has_set { Some(set_tramp) } else { None },
                ud,
                None,
            )
        })?;
        self.keep.push(b);
        Ok(self)
    }

    /// A script class `name` for Rust objects of type T. An object a script makes (`ctor`) is owned by the scripts and
    /// dropped when the last reference to it is gone.
    pub fn def_class<T: 'static>(&mut self, name: &str) -> Result<Class<T>> {
        let n = c_name(name)?;
        let mut raw = ptr::null_mut();
        check(unsafe { ffi::nfcpoly_def_class(self.raw, n.as_ptr(), Some(drop_box::<T>), &mut raw) })?;
        Ok(Class { raw, ctx: self as *mut Context, _t: PhantomData })
    }
}

impl Drop for Context {
    fn drop(&mut self) {
        unsafe { ffi::nfcpoly_context_free(self.raw) };
        self.keep.clear();
    }
}

/// A registered class (see `Context::def_class`). Valid while its context lives.
pub struct Class<T: 'static> {
    raw: *mut ffi::nfcpoly_class,
    ctx: *mut Context,
    _t: PhantomData<*mut T>,
}

impl<T: 'static> Class<T> {
    fn keep(&self, b: Box<dyn Any>) {
        unsafe { (*self.ctx).keep.push(b) }
    }
    pub fn ctor<F>(&self, min_args: i32, max_args: i32, f: F) -> Result<&Self>
    where
        F: FnMut(&[Value]) -> Result<T> + 'static,
    {
        let mut b: Box<Box<CtorFn<T>>> = Box::new(Box::new(f));
        let ud = &mut *b as *mut Box<CtorFn<T>> as *mut c_void;
        check(unsafe { ffi::nfcpoly_class_ctor(self.raw, min_args, max_args, ctor_tramp::<T>, ud) })?;
        self.keep(b);
        Ok(self)
    }
    pub fn method<F>(&self, name: &str, min_args: i32, max_args: i32, f: F) -> Result<&Self>
    where
        F: FnMut(&mut T, &[Value]) -> Result<Value> + 'static,
    {
        let n = c_name(name)?;
        let mut b: Box<Box<MethodFn<T>>> = Box::new(Box::new(f));
        let ud = &mut *b as *mut Box<MethodFn<T>> as *mut c_void;
        check(unsafe { ffi::nfcpoly_class_method(self.raw, n.as_ptr(), min_args, max_args, method_tramp::<T>, ud) })?;
        self.keep(b);
        Ok(self)
    }
    /// obj.name reads through `get`; obj.name = v writes through `set` when given.
    pub fn property<G, S>(&self, name: &str, mut get: G, set: Option<S>) -> Result<&Self>
    where
        G: FnMut(&mut T) -> Result<Value> + 'static,
        S: FnMut(&mut T, &Value) -> Result<()> + 'static,
    {
        let n = c_name(name)?;
        let has_set = set.is_some();
        let mut set = set;
        // The C API passes one userdata to the getter and the setter: one closure, told apart by the argument count.
        let mut b: Box<Box<MethodFn<T>>> = Box::new(Box::new(move |t: &mut T, a: &[Value]| match (a.first(), set.as_mut()) {
            (Some(v), Some(s)) => s(t, v).map(|_| Value::nil()),
            _ => get(t),
        }));
        let ud = &mut *b as *mut Box<MethodFn<T>> as *mut c_void;
        let setter: Option<ffi::nfcpoly_method> = if has_set { Some(method_tramp::<T>) } else { None };
        check(unsafe { ffi::nfcpoly_class_property(self.raw, n.as_ptr(), method_tramp::<T>, setter, ud) })?;
        self.keep(b);
        Ok(self)
    }
    /// A value for a new object the scripts own.
    pub fn wrap(&self, obj: T) -> Value {
        let p = Box::into_raw(Box::new(obj)) as *mut c_void;
        Value::from_raw(unsafe { ffi::nfcpoly_value_object(self.raw, p, 1) })
    }
}
