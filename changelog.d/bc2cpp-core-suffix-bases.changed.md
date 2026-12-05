- The closed build's core ROM proof keeps a suffixed entry (`String#succ!`,
  `Hash#default=`) only when its base name was read as text, as the engine
  proof already does, so the Wio firmware drops a few more unused natives.
