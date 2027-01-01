// References kept in struct fields are followed like pointer variables; a struct parameter's are reference parameters of
// their own, which covers the captures of a closure.
struct V<'a> { p: &'a mut u32, q: &'a u32 }
struct M<'a> { n: u32, p: &'a mut u32 }
fn local(k: u32) -> u32 { let mut a = k; let b = 5; { let v = V { p: &mut a, q: &b }; *v.p += *v.q; } a }
fn bump(v: V) { *v.p += *v.q; }
fn pass(k: u32) -> u32 { let mut a = k; let b = 7; bump(V { p: &mut a, q: &b }); a }
fn clo(k: u32) -> u32 { let mut t = 0; let mut f = |x: u32| t += x * k; f(2); f(3); t }
fn pick(c: bool, x: u32) -> u32 { let mut a = x; let mut b = x * 10; { let v = V { p: if c { &mut a } else { &mut b }, q: &x }; *v.p += *v.q; } a * 1000 + b }
fn mixed(m: &mut M) { *m.p += m.n; m.n += 1; }
fn twice(k: u32) -> u32 { let mut a = 1; let t = { let mut m = M { n: k, p: &mut a }; mixed(&mut m); mixed(&mut m); m.n }; a * 100 + t }
fn first<'a>(v: V<'a>) -> &'a mut u32 { v.p }
fn back(k: u32) -> u32 { let mut a = k; let b = 2; let r = first(V { p: &mut a, q: &b }); *r += 40; a }
fn apply<F: FnMut()>(mut f: F) { f(); f(); }
fn passed(k: u32) -> u32 { let mut n = k; let d = 3; apply(|| n = n * 2 + d); n }
fn moved(k: u32) -> u32 { let d = k + 1; let f = move |x: u32| x * d; f(3) + f(4) }
fn swap(v: &mut V, w: &mut V) { let t = *v.p; *v.p = *w.p; *w.p = t; }
fn swapped(k: u32) -> u32 { let mut a = k; let mut b = k + 1; let z = 0; { let mut v = V { p: &mut a, q: &z }; let mut w = V { p: &mut b, q: &z }; swap(&mut v, &mut w); } a * 100 + b }
fn main() {
    println!("{}", local(1));
    println!("{}", pass(2));
    println!("{}", clo(3));
    println!("{}", pick(true, 4));
    println!("{}", pick(false, 4));
    println!("{}", twice(5));
    println!("{}", back(6));
    println!("{}", passed(7));
    println!("{}", moved(8));
    println!("{}", swapped(9));
}
