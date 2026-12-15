// rustc: ok
// nfcxx: ok
struct Guard { value: i32 }
impl Drop for Guard {
    fn drop(&mut self) {}
}
fn main() {
    let guard = Guard { value: 1 };
    let _copy = guard.value;
}
