// A Range is not Copy and has no drop glue: the dump's `COPY;` facts say that its use is a move.
// rustc: E0505
// nfcxx: error
fn main() {
    let r = 0..3;
    let p = &r;
    let s = r;
    println!("{}", p.start + s.end);
}
