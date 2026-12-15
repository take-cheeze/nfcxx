// mrustc places the state byte before the reference in the variant record.
#[derive(PartialEq)]
enum State { First, Rest }

enum Cursor<'a> {
    Map { count: &'a mut usize, state: State },
}

#[inline(never)]
fn advance(cursor: &mut Cursor<'_>) {
    let Cursor::Map { count, state } = cursor;
    **count += if *state == State::First { 1 } else { 10 };
    *state = State::Rest;
}

fn main() {
    let mut count = 0;
    let mut cursor = Cursor::Map { count: &mut count, state: State::First };
    advance(&mut cursor);
    advance(&mut cursor);
    println!("{}", count);
}
