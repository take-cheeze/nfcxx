# Derived Strings take the encoding tag of their receiver: the slices (byteslice, [] with an Integer, Range or String),
# chars and each_char, strip, chomp and chop, the case mappings, *, delete_prefix and delete_suffix, the partition and
# split parts, sub and gsub, scan and scrub. Each line is the encoding name of one result (or its bytesize). The last
# line is 0, the exit status.
out = []
b = "héllo".b
out << b.byteslice(0, 2).encoding.name
out << b.byteslice(1).encoding.name
out << b[1..3].encoding.name
out << b[1].encoding.name
out << b["ll"].encoding.name
"hé".b.each_char { |c| out << c.encoding.name << c.bytesize.to_s }
"ab".encode("US-ASCII").each_char { |c| out << c.encoding.name }
out << "  ab  ".encode("US-ASCII").strip.encoding.name
out << "  ab  ".b.lstrip.encoding.name
out << "  ab  ".encode("US-ASCII").rstrip.encoding.name
out << "ab\n".b.chomp.encoding.name
out << "ab".b.chop.encoding.name
out << "ab".encode("US-ASCII").chop.encoding.name
out << "ab".b.upcase.encoding.name
out << "AB".encode("US-ASCII").downcase.encoding.name
out << "ab".b.capitalize.encoding.name
out << "aB".encode("US-ASCII").swapcase.encoding.name
out << ("ab".b * 2).encoding.name
out << ("ab".encode("US-ASCII") * 3).encoding.name
out << "xab".b.delete_prefix("x").encoding.name
out << "abx".encode("US-ASCII").delete_suffix("x").encoding.name
out << "abc".b.delete_prefix("z").encoding.name
pa = "a=b".b.partition("=")
out << pa[0].encoding.name << pa[1].encoding.name << pa[2].encoding.name
pr = "a=b=c".encode("US-ASCII").rpartition("=")
out << pr[0].encoding.name << pr[1].encoding.name << pr[2].encoding.name
pm = "abc".b.partition("z")
out << pm[0].encoding.name << pm[2].encoding.name
parts = "a,b,c".b.split(",")
out << parts[0].encoding.name << parts[2].encoding.name
awk = " x  y ".encode("US-ASCII").split(" ")
out << awk[0].encoding.name << awk[1].encoding.name
out << "a-b".b.sub("-", "+").encoding.name
out << "a-b".encode("US-ASCII").gsub(/-/, "+").encoding.name
out << "a-b".b.sub("z", "+").encoding.name
out << "aaa".encode("US-ASCII").gsub("a", "b").encoding.name
scanned = "a1b22".b.scan(/\d+/)
out << scanned[0].encoding.name << scanned[1].bytesize.to_s
out << "ab".b.scrub.encoding.name
out << "a\xffb".b.scrub.encoding.name
out << "a\xffb".b.scrub.bytesize.to_s
out << "a\xffb".force_encoding("US-ASCII").scrub.encoding.name
out << "a\xffb".force_encoding("US-ASCII").scrub.bytesize.to_s
out << "a\xffb".scrub.encoding.name
out << "ab".scrub.encoding.name
out << "x".b.to_s.encoding.name
out << "ab".b.byteslice(0).encoding.name
out << ("a\xffb".b.scrub("?")).bytesize.to_s
$stdout.write(out.join("\n") + "\n")
0
