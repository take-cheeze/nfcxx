// nfcpoly from Rust (lib/poly/rust): a static library whose nfcpoly_rust_main is called by main.c, linked by nfcxx with
// the C++ side. Run by tests/poly/rust/run.sh; the language is the first argument ("ast" by default).
use nfcpoly::{Context, Error, ErrorKind, Kind, Value};
use std::cell::Cell;
use std::rc::Rc;

struct Counter {
    count: i64,
}

use std::sync::atomic::{AtomicI32, Ordering::Relaxed};
static CHECKS: AtomicI32 = AtomicI32::new(0);
static FAILURES: AtomicI32 = AtomicI32::new(0);
macro_rules! check {
    ($c:expr) => {{
        CHECKS.fetch_add(1, Relaxed);
        if !$c {
            println!("FAIL line {}: {}", line!(), stringify!($c));
            FAILURES.fetch_add(1, Relaxed);
        }
    }};
}

fn run(lang: &str) -> Result<(), Error> {
    // The snippets: Lua syntax for ast/lua, else Ruby.
    let lua = lang == "ast" || lang == "lua";
    let s = |l: &'static str, r: &'static str| if lua { l } else { r };
    {
        let mut ctx = Context::new();
        ctx.bind_fn("twice", 1, 1, |a| Ok(Value::from(a[0].as_i64()? * 2)))?;
        ctx.bind_fn("fail_fn", 0, 0, |_| Err(Error::raise("DiskError", "disk on fire")))?;
        let level = Rc::new(Cell::new(7i64));
        let (l1, l2) = (level.clone(), level.clone());
        ctx.bind_variable("level", move || Ok(Value::from(l1.get())), Some(Box::new(move |v: &Value| { l2.set(v.as_i64()?); Ok(()) })))?;
        let counter = ctx.def_class::<Counter>("Counter")?;
        counter
            .ctor(0, 1, |a| { Ok(Counter { count: if a[0].is_nil() { 0 } else { a[0].as_i64()? } }) })?
            .method("add", 1, 1, |c, a| { c.count += a[0].as_i64()?; Ok(Value::nil()) })?
            .method("value", 0, 0, |c, _| Ok(Value::from(c.count)))?
            .property("count", |c| Ok(Value::from(c.count)), Some(|c: &mut Counter, v: &Value| { c.count = v.as_i64()?; Ok(()) }))?;
        let ctr = counter.wrap(Counter { count: 3 });
        ctx.set("ctr", &ctr)?;

        check!(nfcpoly::languages().iter().any(|l| l == lang));
        check!(ctx.eval(lang, s("return twice(20) + 2", "twice(20) + 2"))?.as_i64()? == 42);
        let arr = ctx.eval(lang, s("return {1, 2, 3}", "[1, 2, 3]"))?;
        check!(arr.kind() == Kind::Array);
        check!(arr.as_vec()?.iter().map(|v| v.as_i64().unwrap()).collect::<Vec<_>>() == vec![1, 2, 3]);
        let f = ctx.eval(lang, s("return function(a, b) return a * b end", "lambda { |a, b| a * b }"))?;
        check!(f.execute(&[Value::from(6), Value::from(7.0)])?.as_f64()? == 42.0);
        check!(ctx.eval(lang, s("local c = Counter.new(5) c:add(2) return c:value()", "c = Counter.new(5); c.add(2); c.value"))?.as_i64()? == 7);
        check!(ctx.eval(lang, s("ctr.count = 11 return ctr.count", "ctr.count = 11; ctr.count"))?.as_i64()? == 11);
        check!(ctr.as_object(&counter)?.count == 11);
        check!(ctx.eval(lang, s("return 'hi' .. '!'", "'hi' + '!'"))?.as_string()? == "hi!");
        check!(ctx.eval(lang, s("return level + 1", "level + 1"))?.as_i64()? == 8);
        ctx.eval(lang, s("level = 99", "self.level = 99"))?;
        check!(level.get() == 99);

        let e = ctx.eval(lang, s("return fail_fn()", "fail_fn")).unwrap_err();
        check!(e.kind == ErrorKind::Host && e.class == "DiskError" && e.message == "disk on fire");
        let e = ctx.eval(lang, s("error('boom')", "raise ArgumentError, 'boom'")).unwrap_err();
        check!(e.kind == ErrorKind::Script && e.class == s("LuaError", "ArgumentError") && e.message.contains("boom"));
        let e = ctx.eval(lang, s("return 1 +", "1 +")).unwrap_err();
        check!(e.kind == ErrorKind::Syntax);
        let e = ctx.eval(lang, s("return twice('x')", "twice('x')")).unwrap_err();
        check!(e.kind == ErrorKind::Script);
        let e = ctx.eval("cobol", "x").unwrap_err();
        check!(e.kind == ErrorKind::Unsupported);
    }
    Ok(())
}

#[no_mangle]
pub extern "C" fn nfcpoly_rust_main(lang: *const std::os::raw::c_char) -> i32 {
    let lang = unsafe { std::ffi::CStr::from_ptr(lang) }.to_string_lossy().into_owned();
    if let Err(e) = run(&lang) {
        println!("FAIL [{}] unexpected error {:?}", lang, e);
        FAILURES.fetch_add(1, Relaxed);
    }
    let (c, f) = (CHECKS.load(Relaxed), FAILURES.load(Relaxed));
    println!("[{}] {} checks, {} failures", lang, c, f);
    if f == 0 { 0 } else { 1 }
}
