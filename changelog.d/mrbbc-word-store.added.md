- mrbbc: `String#bytesplice(start, length, string)`, `Array#pack` of an Integer past 64 bits, and `s.bytesplice(at, 4, [v].pack("V"))` (also
  `L<`, `l<`, `Q<`, `q<`) as one store with neither the Array nor the String made. `File.binread` reads into a String of the file's size.
