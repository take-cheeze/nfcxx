#[no_mangle]
#[inline(never)]
pub extern "C" fn triangle(n: i32) -> i32 {
    let mut s = 0;
    let mut i = 1;
    while i <= n {
        s += i;
        i += 1;
    }
    s
}

#[no_mangle]
pub extern "C" fn main_entry() -> i32 {
    triangle(10)
}
