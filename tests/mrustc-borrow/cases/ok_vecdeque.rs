// rustc: ok
// nfcxx: ok
// VecDeque, with references and without.
use std::collections::*;
fn main() {
    let x = 5;
    let mut d: VecDeque<&i32> = VecDeque::new();
    d.push_back(&x);
    d.push_front(&x);
    println!("{:?} {:?}", d.front(), d.len());
    for y in d.iter() {
        println!("{}", y);
    }
    while let Some(y) = d.pop_front() {
        println!("{}", y);
    }
    let mut e: VecDeque<i32> = VecDeque::new();
    e.push_back(1);
    e[0] = 4;
    if let Some(b) = e.back_mut() {
        *b = 3;
    }
    for z in e {
        println!("{}", z);
    }
}
