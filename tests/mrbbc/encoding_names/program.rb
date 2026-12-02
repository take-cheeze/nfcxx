# Encoding objects' names: name and to_s give the encoding's name (BINARY and ASCII_8BIT are one object, named ASCII-8BIT).
out = []
out << "utf8_name:#{Encoding::UTF_8.name}"
out << "binary_name:#{Encoding::ASCII_8BIT.name}"
out << "binary_alias_to_s:#{Encoding::BINARY.to_s}"
out << "us_ascii_to_s:#{Encoding::US_ASCII.to_s}"
out << "string_encoding_name:#{"x".force_encoding("US-ASCII").encoding.name}"
out << "interpolated:#{Encoding::UTF_8}"
$stdout.write(out.join("\n") + "\n")
0
