// An enum with a droppable payload, read through a reference and dropped at the end of its scope.
// rustc: ok
// nfcxx: ok
enum E { A(Vec<i32>), B(i32) }
fn main() {
    let mut v = Vec::new();
    v.push(1);
    let e = E::A(v);
    let n = match &e { E::A(v) => v.len(), E::B(n) => *n as usize };
    println!("{}", n);
}
