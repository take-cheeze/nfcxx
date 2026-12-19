struct Record {
    key: u64,
    count: u64,
}

#[inline(never)]
fn update(state: &mut u64, key: u64) {
    *state = state.wrapping_add(key);
}

#[inline(never)]
fn read_key(row: &Record, x: u64, state: &mut u64) -> u64 {
    let value = x ^ row.key;
    update(state, value);
    update(state, row.key);
    row.key.wrapping_add(*state)
}

fn main() {
    let row = Record {
        key: 19,
        count: 1000000,
    };
    let mut state = 0;
    let mut total = 0u64;
    for x in 0..row.count {
        total += read_key(&row, x, &mut state);
    }
    println!("{}", total);
}
