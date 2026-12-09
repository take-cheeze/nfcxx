- mrbbc's runtime no longer leaves a dangling GC root after `String#encode` with `invalid: :replace` between the same
  encodings of a non-UTF-8 string, which crashed the collector when nothing else was protected.
