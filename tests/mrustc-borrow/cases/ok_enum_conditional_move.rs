// An enum moved on one branch only, and an Option of a Vec taken apart: the drops left over run
// where the values are still owed.
// rustc: ok
// nfcxx: ok
enum E { A(Vec<i32>, String), B }
fn consume(e: E) -> usize { match e { E::A(v, s) => v.len() + s.len(), E::B => 0 } }
fn first(e: E) -> usize { match e { E::A(v, _) => v.len(), E::B => 0 } }
fn main() {
    let mut v = Vec::new();
    v.push(1);
    let e = E::A(v, String::new());
    let c = first(E::B) == 0;
    let n = if c { consume(e) } else { 0 };
    let o = Some(Vec::<i32>::new());
    let m = match o { Some(w) => w.len(), None => 0 };
    println!("{}", n + m);
}
