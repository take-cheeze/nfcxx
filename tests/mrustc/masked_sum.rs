#[inline(never)]
fn bounded(data: &[u32], key: usize) -> u64 {
    let mut sum = 9u64;
    for &x in data {
        sum += ((x ^ key as u32) & 0xffffff) as u64;
    }
    sum
}

#[inline(never)]
fn overflow(data: &[u32], key: usize) -> u64 {
    let mut sum = 0u64;
    for &x in data {
        sum += ((x ^ key as u32) & 0x1000000) as u64;
    }
    sum
}

fn main() {
    let mut data = vec![0u32];
    let key = 0x12345678000000ffusize;
    for n in 0..=519 {
        let slice = &data[1..];
        assert_eq!(bounded(slice, key), 9 + n * 0xffffff);
        assert_eq!(overflow(slice, key), n * 0x1000000);
        data.push(0xffffff00);
    }
    println!("ok");
}
