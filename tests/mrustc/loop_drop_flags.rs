// Functions with drop flags inlined into a loop: the flags start each iteration with their initial values.
struct D(i32);
impl Drop for D { fn drop(&mut self) { println!("drop {}", self.0); } }
struct P { a: D, b: D }
fn keep(p: P, c: bool) -> Option<D> { if c { Some(p.a) } else { None } }
#[inline] fn maybe(k: i32) -> i32 { let d; if k % 2 == 0 { d = D(100 + k); return d.0; } k }
#[inline] fn outer(k: i32) -> i32 { maybe(k) + maybe(k + 1) }
#[inline(always)] fn unbox(b: Box<P>, c: bool) -> i32 { if c { let x = b.a; x.0 } else { -1 } }
enum E { X(D, D), Z { a: D, b: (D, D) }, Y }
fn mk(k: i32) -> E { match k % 5 { 0 => E::X(D(k), D(k + 1)), 1 => E::Z { a: D(10), b: (D(11), D(12)) }, _ => E::Y } }
fn all(e: E) { println!("all"); }
fn main() {
    for k in 0..3 { println!("== {}", k); all(mk(k)); }
    let mut i = 0;
    while i < 4 { let r = keep(P { a: D(i), b: D(i + 10) }, i % 2 == 0); println!("{}", r.is_some()); i += 1; }
    for k in 0..4 { println!("m {}", outer(k)); }
    for k in 0..4 { println!("u {}", unbox(Box::new(P { a: D(20 + k), b: D(30 + k) }), k == 1)); }
    loop { i -= 1; if i < 0 { break } if i == 2 { continue } println!("l {}", maybe(i)); }
    let bs: Vec<Box<D>> = vec![Box::new(D(50)), Box::new(D(51))];
    for b in bs { let d = *b; println!("bs {}", d.0); }
    let bb = Box::new(Box::new(D(60))); let inner = *bb; let d = *inner; println!("bb {}", d.0);
    let o: Option<Box<P>> = Some(Box::new(P { a: D(70), b: D(71) }));
    if let Some(p) = o { let P { a, .. } = *p; println!("o {}", a.0); }
}
