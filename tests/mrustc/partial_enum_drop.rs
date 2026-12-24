// What is left of an enum after a match arm moved part of it is dropped once, where rustc drops it.
#![allow(warnings)]
struct D(i32);
impl Drop for D {
    fn drop(&mut self) {
        println!("drop {}", self.0);
    }
}
enum E {
    X(D, D),
    Z { a: D, b: (D, D) },
    N(Option<D>, D),
    Y,
}
fn mk(k: i32) -> E {
    if k % 5 == 0 {
        return E::X(D(k * 10), D(k * 10 + 1));
    }
    if k % 5 == 1 {
        return E::Z {
            a: D(k * 10),
            b: (D(k * 10 + 1), D(k * 10 + 2)),
        };
    }
    if k % 5 == 3 {
        return E::N(Some(D(k * 10)), D(k * 10 + 1));
    }
    E::Y
}
fn take(d: D) {
    println!("take {}", d.0);
}
fn all(e: E) {
    match e {
        E::X(a, _) => take(a),
        E::Z { b: (_, c), .. } => take(c),
        E::N(Some(d), _) => take(d),
        E::N(None, x) => take(x),
        E::Y => println!("y"),
    }
    println!("end");
}
fn ret(e: E, k: bool) -> i32 {
    match e {
        E::X(a, _) => {
            if k {
                return a.0;
            }
            take(a);
            1
        }
        E::N(_, x) if k => x.0,
        _ => 3,
    }
}
fn q(r: Result<(D, D), D>) -> Result<i32, D> {
    let (a, _) = r?;
    Ok(a.0)
}
fn lp() {
    for k in 0..7 {
        let e = mk(k + 20);
        let v = match e {
            E::X(_, b) => b,
            E::Z { a, .. } => {
                if k > 3 {
                    break;
                }
                a
            }
            E::N(None, _) => continue,
            E::N(_, c) => c,
            _ => {
                println!("skip");
                continue;
            }
        };
        println!("v {}", v.0);
    }
}
fn wl() {
    let mut o = Some((D(1), D(2)));
    while let Some((a, _)) = o {
        println!("w {}", a.0);
        o = if a.0 < 4 {
            Some((D(a.0 + 2), D(a.0 + 3)))
        } else {
            None
        };
    }
}
fn gen<T, U>(o: Result<(T, U), U>) -> Option<T> {
    match o {
        Ok((t, _)) => Some(t),
        Err(_) => None,
    }
}
fn reassign() {
    let mut e = mk(5);
    if let E::X(a, _) = e {
        take(a);
    }
    println!("re");
    e = mk(6);
    println!("re2");
}
fn cond(e: E, k: bool) {
    if k {
        if let E::X(_, b) = e {
            take(b);
        }
    }
    println!("cond");
}
fn letelse(e: E) {
    let E::X(a, _) = e else {
        println!("no");
        return;
    };
    println!("le {}", a.0);
}
fn main() {
    for k in 0..5 {
        println!("== {}", k);
        all(mk(k));
        println!("{}", ret(mk(k + 5), true));
        println!("{}", ret(mk(k + 10), false));
        cond(mk(k + 30), k % 2 == 0);
        letelse(mk(k + 40));
    }
    if let Ok(x) = q(Ok((D(900), D(901)))) {
        println!("{}", x)
    }
    if let Err(d) = q(Err(D(902))) {
        println!("e {}", d.0)
    }
    lp();
    wl();
    reassign();
    if let Some(t) = gen::<D, D>(Ok((D(910), D(911)))) {
        println!("{}", t.0)
    }
    gen::<D, D>(Err(D(912)));
    gen::<i32, D>(Ok((1, D(913))));
}
