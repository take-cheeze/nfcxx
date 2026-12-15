// The associated type bound introduces an anonymous generic parameter.
fn byte_count<I: Iterator<Item = impl AsRef<[u8]>>>(items: I) -> usize {
    items.map(|item| item.as_ref().len()).sum()
}

fn main() {
    println!("{}", byte_count(["one", "two", "三"].into_iter()));
    println!("{}", byte_count([[1u8, 2], [3, 4]].into_iter()));
    println!("{:02x?}", [10u8, 15, 255]);
}
