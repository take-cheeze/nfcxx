// Enums tagged by a niche in a bool (Option<State>, Option<Option<bool>>): the tag is compared as a byte.
use std::hint::black_box;

enum State {
    Group { depth: u32, flag: bool },
    Alt(Vec<u8>),
}

fn name(s: Option<State>) -> String {
    match s {
        None => "none".to_string(),
        Some(State::Group { depth, flag }) => format!("group {} {}", depth, flag),
        Some(State::Alt(v)) => format!("alt {}", v.len()),
    }
}

// #[repr(C, u8)]: the tag first, the variants after it (a variant's field is not at offset 0).
#[repr(C, u8)]
#[derive(Clone, Copy)]
enum Selector {
    Bump(u8),
    Large(u8),
    Immix(u8),
    None,
}

fn slot(s: Selector, table: &[u32; 4]) -> u32 {
    match s {
        Selector::Bump(i) => table[i as usize],
        Selector::Large(i) => table[i as usize] + 100,
        Selector::Immix(i) => table[i as usize] + 200,
        Selector::None => 0,
    }
}

fn main() {
    let v: Vec<Option<Option<bool>>> = black_box(vec![Some(Some(true)), None, Some(None), Some(Some(false))]);
    let d: Vec<String> = v.iter().map(|x| format!("{:?}", x)).collect();
    println!("{}", d.join(" "));
    let mut st = black_box(vec![State::Alt(vec![1, 2]), State::Group { depth: 3, flag: true }]);
    println!("{} {} {}", name(st.pop()), name(st.pop()), name(st.pop()));
    let t = [10, 11, 12, 13];
    let sel = black_box([Selector::Bump(3), Selector::Large(0), Selector::Immix(1), Selector::None]);
    println!("{:?}", sel.iter().map(|s| slot(*s, &t)).collect::<Vec<u32>>());
}
