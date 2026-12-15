// rustc: E0502
// nfcxx: error
// diag: loan-conflict: var0
// IndexMut borrows v exclusively before the index reads v.
fn main() {
    let mut v: Vec<i32> = Vec::new();
    v.push(1);
    v[v.len() - 1] = 7;
    let _n = v.len();
}
