- `-fborrowck` accepts `v.push_back(v[i])` on a local vector or deque, and a variable that an `if` or `switch` declares with no value
  (`if (long v; f() && (v = g()) != 0)`), which it reported as `loan-conflict` and `use-after-scope`.
