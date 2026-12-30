- mrbbc: a self call bound direct to a method that only stores a packed word (`def put32(out, at, v) =
  out.bytesplice(at, 4, [v].pack("V"))`) stores the word where the call is, and makes the call only when the store does not
  take it (WORD_STORE_CALL, part of `--no-inline-calls`).
