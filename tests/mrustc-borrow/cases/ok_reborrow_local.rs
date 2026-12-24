// Reborrows of a local reference's loan, one after the other, and a two-phase receiver through
// a `&mut Vec`.
// rustc: ok
// nfcxx: ok
struct S { x: i32, y: i32 }
fn push_len(v: &mut Vec<i32>) { v.push(v.len() as i32); }
fn main() {
    let mut s = S { x: 0, y: 0 };
    let r = &mut s;
    let a = &mut r.x;
    *a = 1;
    let b = &mut r.x;
    *b += 2;
    let c = &r.y;
    let d = &r.x;
    println!("{}", *c + *d);
    let mut v = Vec::new();
    push_len(&mut v);
    println!("{}", v.len());
}
