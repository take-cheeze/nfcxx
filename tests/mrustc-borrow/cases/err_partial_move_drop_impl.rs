// rustc: E0509
// nfcxx: error
// diag: E0509
// A destructor must receive the whole value, even for a single-field struct.
struct Guard {
    v: Vec<i32>,
}
impl Drop for Guard {
    fn drop(&mut self) {}
}
fn take(v: Vec<i32>) -> usize {
    v.len()
}
fn main() {
    let g = Guard { v: Vec::new() };
    take(g.v);
}
