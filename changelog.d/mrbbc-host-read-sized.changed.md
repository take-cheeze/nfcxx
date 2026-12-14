- mrbbc runtime: `File.open` of a file whose size `stat` gives reads it straight into a String of that size, instead of
  a doubling buffer and a copy of it: a whole-file read holds one copy of the file at its peak.
