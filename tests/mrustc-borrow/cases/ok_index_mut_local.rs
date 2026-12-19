// rustc: ok
// nfcxx: ok
// The read finishes in a separate statement before the exclusive receiver.
fn main() {
    let mut v = Vec::new();
    v.push(1);
    let last = v.len() - 1;
    v[last] = 7;
}
