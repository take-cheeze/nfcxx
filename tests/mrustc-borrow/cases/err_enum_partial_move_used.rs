// rustc: E0382
// nfcxx: error
// diag: use-after-move
// An enum matched again after its payload was moved out.
#![allow(warnings)]
enum E {
    A(Vec<i32>, String),
    C,
}
fn one(e: E) -> usize {
    let n = match e {
        E::A(v, _) => v.len(),
        E::C => 0,
    };
    match e {
        E::A(..) => n,
        E::C => 0,
    }
}
fn main() {
    println!("{}", one(E::A(Vec::new(), String::new())));
}
