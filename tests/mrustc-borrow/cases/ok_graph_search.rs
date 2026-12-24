// rustc: ok
// nfcxx: ok
// A breadth-first search with a map, a set and a queue.
use std::collections::*;
fn main() {
    let mut g: BTreeMap<i32, Vec<i32>> = BTreeMap::new();
    g.insert(0, vec![1, 2]);
    g.insert(1, vec![2]);
    g.insert(2, vec![]);
    let mut seen = HashSet::new();
    let mut q = VecDeque::new();
    q.push_back(0);
    while let Some(n) = q.pop_front() {
        if !seen.insert(n) {
            continue;
        }
        if let Some(v) = g.get(&n) {
            for x in v {
                q.push_back(*x);
            }
        }
    }
    println!("{}", seen.len());
}
