# Encoding objects' inspect, and String#encode / encode! between the three encodings. The conversions lowered keep the bytes
# (ASCII bytes into any of the three, and any bytes to the same encoding); the last line raises an
# Encoding::UndefinedConversionError, uncaught, so the exit status is 1.
out = []
out << Encoding::UTF_8.inspect
out << Encoding::BINARY.inspect
out << Encoding::US_ASCII.inspect
out << "a".encode("UTF-8").encoding.inspect
out << "a".encode("US-ASCII").encoding.name
out << "a".b.encode("UTF-8").encoding.name
out << "a".force_encoding("BINARY").encode(Encoding::UTF_8).encoding.name
out << "a".encode!("US-ASCII").encoding.name
out << "é".encode("UTF-8").bytesize.to_s
out << "é".encode("UTF-8").valid_encoding?.to_s
out << "abc".dup.encode!("BINARY").encoding.name
out << "x".encode(Encoding::US_ASCII).encoding.name
out << "é".b.encode("binary").bytesize.to_s
$stdout.write(out.join("\n") + "\n")
"é".encode("US-ASCII")
