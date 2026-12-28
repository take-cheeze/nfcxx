- C++ borrow checker: a test asked twice is one test where nothing was written in between, so `if (big(n)) p = &k; ... if
  (!big(n)) use(p);` is no longer reported, nor the same with a flag read through a pointer, in an array or in a
  `vector<bool>`.
