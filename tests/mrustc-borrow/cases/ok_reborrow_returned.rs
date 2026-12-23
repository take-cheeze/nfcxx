// A reborrow returned to the caller, and one made in each loop iteration.
// rustc: ok
// nfcxx: ok
struct S { x: i32, y: i32 }
fn get(s: &mut S) -> &mut i32 { &mut s.x }
fn bump(s: &mut S) {
    for _ in 0..3 {
        let a = &mut s.y;
        *a += 1;
    }
}
fn g(s: &mut S) { s.y += 1; }
fn twice(s: &mut S) { g(s); g(s); let a = &mut s.x; *a += 1; g(s); }
fn main() {
    let mut s = S { x: 0, y: 0 };
    *get(&mut s) = 4;
    bump(&mut s);
    twice(&mut s);
    println!("{}", s.x + s.y);
}
