// A reference into an enum's payload that outlives the enum: its drop at the scope end conflicts.
// rustc: E0597
// nfcxx: error
enum E { A(Vec<i32>), B }
fn main() {
    let w: Vec<i32> = Vec::new();
    let r: &Vec<i32>;
    {
        let mut v = Vec::new();
        v.push(1);
        let e = E::A(v);
        r = match &e { E::A(v) => v, E::B => &w };
    }
    println!("{}", r.len());
}
