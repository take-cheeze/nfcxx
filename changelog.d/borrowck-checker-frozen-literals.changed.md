- The borrow checker allocates about 30% fewer objects, with the same output: its string literals are frozen, the small strings
  and layouts it made again and again are made once, and its hottest walks no longer use `each_with_index`.
