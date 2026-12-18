enum Packet<'a> {
    Empty,
    Data(&'a [u8]),
}

#[inline(never)]
fn packet(bytes: &[u8], present: bool) -> Packet<'_> {
    if present {
        Packet::Data(bytes)
    } else {
        Packet::Empty
    }
}

fn main() {
    let bytes = [7u8, 9, 11];
    assert!(matches!(packet(&bytes, false), Packet::Empty));
    match packet(&bytes, true) {
        Packet::Data(data) => assert_eq!(data, &bytes),
        Packet::Empty => panic!(),
    }
    println!("ok");
}
