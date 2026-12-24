// An enum moved into a function (which drops it) while a reference into its payload is live.
// rustc: E0505
// nfcxx: error
enum E { A(Vec<i32>), B }
fn consume(e: E) -> usize { match e { E::A(v) => v.len(), E::B => 0 } }
fn main() {
    let w: Vec<i32> = Vec::new();
    let mut v = Vec::new();
    v.push(1);
    let e = E::A(v);
    let r = match &e { E::A(v) => v, E::B => &w };
    let n = consume(e);
    println!("{}", r.len() + n);
}
