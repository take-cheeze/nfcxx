// Two `&mut r.x` through a local `&mut S`: reborrows of the local's own loan.
// rustc: E0499
// nfcxx: error
// diag: loan-conflict
struct S { x: i32, y: i32 }
fn main() {
    let mut s = S { x: 0, y: 0 };
    let r = &mut s;
    let a = &mut r.x;
    let b = &mut r.x;
    *a = 1;
    *b = 2;
    println!("{}", r.x + r.y);
}
