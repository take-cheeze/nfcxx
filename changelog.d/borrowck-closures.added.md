- The Path B borrow checker accepts closures that capture by reference (`[&]`, `[&x]`) where they cannot outlive the places they
  refer to (`docs/notes/pathb-borrowck.md`, "Loan-carrying closures"). A lambda passed by value to a library algorithm that only calls
  it (`std::sort`, `stable_sort`, `for_each`, `find_if`, `find_if_not`, `count_if`, `any_of`, `all_of`, `none_of`, `transform`,
  `remove_if`, `partition`, `stable_partition`, `max_element`, `min_element`, `accumulate`, `replace_if`, `copy_if` over vector
  or string iterators) gets the held effects of its call operators at the call, so a captured referent that ended is
  `use-after-scope` and a closure that grows the vector the algorithm walks (or one a live reference points into) is
  `loan-conflict`. A `std::function` built from such a lambda, in a local that stays in its frame, holds the places the closure's
  reference members hold: its calls read and write them (a recursive `[&]` function captures itself), copies and moves carry
  them, and it may not be returned, thrown, stored in a global, an out parameter, a container, a `shared_ptr` or a closure, or
  handed to any callee but the library's `std::function` members (refused, never accepted); closures that capture `this`, a
  pointer, a view or a function pointer stay refused.
