- nfcast-js: a string keeps its text in its own cell (one allocation instead of two), so programs that build or cut strings
  and match regular expressions execute about a sixth fewer instructions. `length` of a typed array, stores into a
  `Uint8ClampedArray` and `State::get_index` / `State::set_index` have a fast path: loops over typed arrays take about half the time.
