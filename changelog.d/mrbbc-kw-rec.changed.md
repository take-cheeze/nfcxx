mrbbc: with compact sends a call with literal keywords builds no Hash when the method found only binds its keywords: the
callee reads the pairs from the caller's registers (KW_REC, `mrbbc_send_ic_kw`; `--no-kw-rec` turns it off), and such a
method called without keywords gets no empty Hash either. Any other callee, and a call with an unknown or a missing
keyword, gets the Hash as before. In a loop of `o.f(i, a: 1, b: i)` a call takes 50 ns in place of 88, and a call without
keywords of a method with keyword defaults 25 ns in place of 38.
