// What a caller would have to be given back is left out: a reference reseated in a struct behind `&mut`, and a
// returned struct that holds references.
struct W<'a> {
    p: &'a u32,
    q: &'a u32,
}

fn reseat<'a>(w: &mut W<'a>, x: &'a u32) {
    w.p = x;
}

fn reseated(k: u32) -> u32 {
    let a = k;
    let b = 100;
    let mut w = W { p: &a, q: &a };
    reseat(&mut w, &b);
    *w.p + *w.q
}

fn make<'a>(x: &'a u32) -> W<'a> {
    W { p: x, q: x }
}

fn made(k: u32) -> u32 {
    let w = make(&k);
    *w.p + *w.q
}

fn main() {
    println!("{} {}", reseated(3), made(4));
}
