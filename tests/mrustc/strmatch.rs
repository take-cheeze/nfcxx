// A match on a &str (SWITCHVALUE with string arms), the empty string included, and statics with a NUL before a
// digit and a non-ASCII string.
static BYTES: &[u8] = b"\x001\x0012";
static WORDS: [&str; 2] = ["\u{3c2}x", ""];

#[inline(never)]
fn kind(s: &str) -> u32 {
    match s {
        "cgroup" => 1,
        "cgroup2" => 2,
        "" => 3,
        _ => 0,
    }
}

fn main() {
    let v: Vec<String> = vec!["cgroup".into(), "cgroup2".into(), "".into(), "cgrou".into(), "other".into()];
    let k: Vec<u32> = v.iter().map(|s| kind(s)).collect();
    println!("{:?}", k);
    println!("{:?} {:?}", BYTES, WORDS);
}
