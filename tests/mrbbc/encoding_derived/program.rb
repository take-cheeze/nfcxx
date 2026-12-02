# Derived Strings keep the encoding their operands give: dup and clone keep the receiver's tag, and + takes the common
# encoding, or the one of the operand that is not ASCII-only (Encoding::CompatibilityError when both are non-ASCII and differ).
# The last line raises that error, uncaught, so the exit status is 1.
out = []
out << "é".b.dup.encoding.name
out << "x".encode("US-ASCII").clone.encoding.name
out << ("x".encode("US-ASCII") + "é").encoding.name
out << ("é".b + "a").encoding.name
out << ("a".b + "é").encoding.name
out << ("x".encode("US-ASCII") + "y").encoding.name
out << ("é".b + "é".b).bytesize.to_s
out << ("é".b.dup + "z").bytesize.to_s
$stdout.write(out.join("\n") + "\n")
"é".b + "é"
