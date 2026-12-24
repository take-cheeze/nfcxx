// rustc: E0505
// nfcxx: error
// The items of an array's iterator hold the references of its elements.
struct P<'a> {
    n: &'a String,
    k: i32,
}
fn main() {
    let s = String::from("a");
    let t = String::from("b");
    let mut it = [P { n: &s, k: 1 }, P { n: &t, k: 2 }].into_iter();
    let p = it.next().unwrap();
    drop(t);
    println!("{} {}", p.n, p.k);
}
