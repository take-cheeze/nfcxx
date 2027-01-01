// rustc: ok
// nfcxx: ok
// The temporary a reborrowed slice is copied out of does not keep its loan into the next iteration.
struct P { x: u32 }
fn bumpall(s: &mut [P]) { let mut i = 0; while i < s.len() { s[i].x += 1; i += 1; } }
fn main() { let mut a = [P { x: 1 }, P { x: 3 }]; bumpall(&mut a); println!("{}", a[0].x * 10 + a[1].x); }
