# Encoding objects: String#encoding gives the Encoding object of the string's tag, and the Encoding constants are those objects
# (BINARY is ASCII_8BIT). Comparisons are by identity.
out = []
out << "literal_utf8:#{"x".encoding == Encoding::UTF_8}"
out << "binary:#{"x".force_encoding("BINARY").encoding == Encoding::ASCII_8BIT}"
out << "ascii:#{"x".force_encoding("US-ASCII").encoding == Encoding::US_ASCII}"
out << "binary_is_ascii8bit:#{Encoding::BINARY == Encoding::ASCII_8BIT}"
out << "not_equal:#{"x".encoding != Encoding::US_ASCII}"
out << "retag:#{"x".force_encoding("US-ASCII").force_encoding("UTF-8").encoding == Encoding::UTF_8}"
$stdout.write(out.join("\n") + "\n")
0
