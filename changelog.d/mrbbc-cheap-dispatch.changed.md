- mrbbc: cheaper method calls. A method that nothing reads the block of no longer copies it to its frame, a send through the
  shared dispatcher makes one call less, and the C dispatcher's branch for methods left out as uncalled is one call.
