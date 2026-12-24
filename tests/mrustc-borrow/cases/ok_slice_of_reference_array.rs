// rustc: ok
// nfcxx: ok
// Slices made of arrays of references.
fn show(v: &[&str]) {
    for s in v {
        println!("{}", s);
    }
}
fn main() {
    let s = String::from("q");
    show(&["a", "b"]);
    show(&[&s, "c"]);
}
