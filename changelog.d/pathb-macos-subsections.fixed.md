- Path B on macOS: two units with the same inline function's static variable, or a strong definition next to a weak one, no longer
  fail to link with a duplicate symbol; `ld -r` keeps the exception tables right; `-dead_strip` drops single functions.
- Path B on macOS: an `extern __thread` variable of another unit is read correctly (it gave garbage).
