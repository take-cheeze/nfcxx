// An enum returned by a function, whose variant the caller does not know: each arm moves its payload out,
// and what is left is dropped where the enum's scope ends.
// rustc: ok
// nfcxx: ok
enum E { A(Vec<i32>), B(String), C }
fn mk(c: i32) -> E {
    if c == 0 { E::A(Vec::new()) } else if c == 1 { E::B(String::new()) } else { E::C }
}
fn main() {
    let e = mk(1);
    let n = match e { E::A(v) => v.len(), E::B(s) => s.len(), E::C => 0 };
    println!("{}", n);
}
