- Path B: a value computed before a call whose `try` block was inlined, and used after it (`f(1) + g(n)`), is no longer 0 when the handler
  ran. A file with such a call is also compiled with the optimizer again, where it silently was not.
