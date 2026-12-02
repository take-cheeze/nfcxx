# Limited encodings: force_encoding retags a String's bytes (UTF-8, ASCII-8BIT or US-ASCII, with the BINARY and ASCII aliases,
# in any letter case), and valid_encoding? checks the bytes under that tag. Each probe prints one line.
out = []
out << "utf8_bad:#{"\xff".force_encoding("UTF-8").valid_encoding?}"
out << "utf8_good:#{"é".valid_encoding?}"
out << "binary_high:#{"é".force_encoding("ASCII-8BIT").valid_encoding?}"
out << "ascii_high:#{"é".force_encoding("US-ASCII").valid_encoding?}"
out << "ascii_plain:#{"abc".force_encoding("US-ASCII").valid_encoding?}"
out << "binary_alias:#{"\xff".force_encoding("binary").valid_encoding?}"
out << "ascii_alias:#{"\x80".force_encoding("ascii").valid_encoding?}"
out << "lower_case:#{"x".force_encoding("utf-8").valid_encoding?}"
out << "back_to_utf8:#{"é".force_encoding("ASCII-8BIT").force_encoding("UTF-8").valid_encoding?}"
out << "truncated:#{"\xe6\x97".force_encoding("UTF-8").valid_encoding?}"
begin
  "x".force_encoding("NOPE")
rescue ArgumentError => e
  out << "unknown_name:ArgumentError"
end
$stdout.write(out.join("\n") + "\n")
0
