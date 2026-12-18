use std::cell::Cell;

struct Item<'a>(&'a Cell<u64>, u64);
impl Drop for Item<'_> {
    fn drop(&mut self) {
        self.0.set(self.0.get() * 10 + self.1);
    }
}

struct Pair<'a>(Item<'a>, Item<'a>);
impl Drop for Pair<'_> {
    fn drop(&mut self) {
        self.0.0.set(self.0.0.get() * 10 + 1);
    }
}

struct Outer<'a>(Pair<'a>, Item<'a>);

#[inline(never)]
fn exercise(log: &Cell<u64>, early: bool) {
    let value = Outer(Pair(Item(log, 2), Item(log, 3)), Item(log, 4));
    assert_eq!(value.0.1.1 + value.1.1, 7);
    if early {
        drop(value);
        log.set(log.get() * 10 + 5);
    }
}

fn main() {
    let log = Cell::new(0);
    exercise(&log, true);
    exercise(&log, false);
    println!("{}", log.get());
}
