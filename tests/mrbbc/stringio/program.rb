require 'stringio'
out = []
io = StringIO.new("one\ntwo\nthree")
out << io.gets << io.read(2) << io.getc << io.pos << io.eof? << io.read << io.eof? << io.gets
io.rewind
out << io.readlines << io.lineno
out << StringIO.new("a b\nc").each_line.map { |l| l.chomp }
w = StringIO.new
w.puts "x", ["y", ["z"]]
w << "tail" << 1
w.print "p", "q"
w.printf("%03d", 7)
w.putc ?!
w.write("a", "b")
out << w.string << w.pos << w.size
w.rewind
w.write("XY")
out << w.string
w.truncate(3)
out << w.string
r = StringIO.new("hello")
out << r.getc << r.getc << r.pos << r.read.bytesize
sub = Class.new(StringIO) { def initialize(*) = super }
out << sub.new("zz").read
out << StringIO.open("blk") { |s| s.read }
c = StringIO.new(+"abc")
c.ungetc("Z")
out << c.read << c.closed? << c.close << c.closed?
out << StringIO.new("a,b,c").gets(",") << StringIO.new("line\n").gets(chomp: true)
puts out.inspect
