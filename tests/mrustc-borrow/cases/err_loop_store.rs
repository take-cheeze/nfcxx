// rustc: E0499
// nfcxx: error
// diag: loan-conflict
// A borrow from one iteration stored in a variable that outlives the loop. `keep = r` is a reborrow of `r`'s
// loan, which it keeps live, so taking `&mut x` again in the next iteration conflicts, as rustc reports.
fn main() {
    let mut x = 1;
    let mut keep: &mut i32 = &mut 0;
    let mut i = 0;
    while i < 2 {
        let r = &mut x;
        if i == 0 {
            keep = r;
        }
        i += 1;
    }
    *keep += 1;
}
